// SPDX-License-Identifier: GPL-3.0-only
#include "gpu.h"

#include "parse.h"

namespace omen {
namespace {

constexpr uint32_t CMD_WRITE = 0x02;
constexpr uint32_t GPU_MUX = 0x52;            // with CMD_READ / CMD_WRITE
constexpr uint32_t SYSTEM_DESIGN_DATA = 0x28; // with CMD_GAMING
constexpr uint8_t MUX_HYBRID = 0, MUX_DISCRETE = 1;

} // namespace

void Gpu::init() {
    uint8_t design[128] = {}, value[4] = {};
    mux_ = bios_.query(CMD_GAMING, SYSTEM_DESIGN_DATA, nullptr, 0, design, sizeof(design)) == 0 &&
           (design[7] & 0x08) && bios_.query(CMD_READ, GPU_MUX, nullptr, 0, value, sizeof(value)) == 0;
    activeDiscrete_ = pendingDiscrete_ = mux_ && value[0] == MUX_DISCRETE;

    // The firmware may report a new setting before the restart applies it, so
    // within one boot trust what was recorded.
    uint64_t boot = platform_.bootTimeSeconds();
    if (auto kv = store_.load("gpu")) {
        auto saved = parseUint((*kv)["boot"], 0xFFFFFFFFul);
        if (saved && (*saved > boot ? *saved - boot : boot - *saved) < 120) {
            activeDiscrete_ = mux_ && (*kv)["active_discrete"] == "1";
            pendingDiscrete_ = mux_ && (*kv)["pending_discrete"] == "1";
        }
    }
    // Discrete mode chosen in BIOS setup while we had the GPU disabled.
    if (activeDiscrete_ && nvidiaPresent() && !nvidiaEnabled()) platform_.setNvidiaEnabled(true);
    save();
}

void Gpu::save() {
    store_.save("gpu", {{"boot", std::to_string(platform_.bootTimeSeconds())},
                        {"active_discrete", activeDiscrete_ ? "1" : "0"},
                        {"pending_discrete", pendingDiscrete_ ? "1" : "0"}});
}

bool Gpu::nvidiaPresent() {
    for (const auto& a : platform_.displayAdapters())
        if (a.nvidia) return true;
    return false;
}

bool Gpu::nvidiaEnabled() {
    for (const auto& a : platform_.displayAdapters())
        if (a.nvidia && a.enabled) return true;
    return false;
}

bool Gpu::integratedUsable() {
    for (const auto& a : platform_.displayAdapters())
        if (!a.nvidia && a.enabled) return true;
    return false;
}

bool Gpu::writeMux(bool discrete) {
    uint8_t data[4] = {discrete ? MUX_DISCRETE : MUX_HYBRID, 0, 0, 0};
    if (bios_.query(CMD_WRITE, GPU_MUX, data, sizeof(data), nullptr, 0) != 0) return false;
    pendingDiscrete_ = discrete;
    save();
    return true;
}

std::string Gpu::status() {
    if (!nvidiaPresent()) return "supported=0 mode=unknown next=unknown modes=";
    bool off = !nvidiaEnabled();
    auto name = [off](bool discrete) { return discrete ? "nvidia" : off ? "integrated" : "hybrid"; };
    std::string modes;
    // In discrete mode the integrated GPU is hidden, so go through hybrid.
    if (integratedUsable() && !activeDiscrete_) modes += "integrated,";
    modes += "hybrid";
    if (mux_) modes += ",nvidia";
    return std::string("supported=1 mode=") + name(activeDiscrete_) + " next=" + name(pendingDiscrete_) +
           " modes=" + modes;
}

Gpu::Result Gpu::setMode(const std::string& mode) {
    if (!nvidiaPresent()) return {false, "no NVIDIA GPU found"};
    if (mode != "nvidia" && mode != "hybrid" && mode != "integrated")
        return {false, "mode must be integrated, hybrid or nvidia"};

    if (mode == "integrated") {
        if (activeDiscrete_) return {false, "switch to Hybrid and restart first"};
        if (!integratedUsable()) return {false, "no working integrated GPU, so NVIDIA stays on"};
        if (pendingDiscrete_ && !writeMux(false)) return {false, "the firmware refused the graphics mode"};
        if (nvidiaEnabled() && !platform_.setNvidiaEnabled(false))
            return {false, "Windows could not disable the NVIDIA GPU; close programs using it and retry"};
        return {true, ""};
    }

    if (mode == "nvidia" && !mux_) return {false, "this laptop has no switchable graphics MUX"};
    if (!nvidiaEnabled() && !platform_.setNvidiaEnabled(true))
        return {false, "Windows could not enable the NVIDIA GPU"};
    bool discrete = mode == "nvidia";
    if (discrete != pendingDiscrete_ && !writeMux(discrete)) return {false, "the firmware refused the graphics mode"};
    return {true, pendingDiscrete_ != activeDiscrete_ ? "restart" : ""};
}

} // namespace omen
