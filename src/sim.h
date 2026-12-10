// SPDX-License-Identifier: GPL-3.0-only
// Fake firmware and machine for the tests and for `omenrgb run --simulate`.
#pragma once
#include <algorithm>
#include <cstring>
#include <vector>

#include "hal.h"

namespace omen {

struct SimBios : IBios {
    struct Call {
        uint32_t command, type;
        std::vector<uint8_t> in;
    };
    std::vector<Call> calls;
    bool record = false;

    uint8_t table[128] = {};
    uint8_t lighting = 228;
    bool victus = true;
    uint8_t maxFan = 0, speed[2] = {20, 22}, temperature = 50;
    uint8_t profileByte = 0, gpuModes[4] = {0, 1, 1, 87};
    uint8_t powerLimits[4] = {};
    bool muxSupported = true;
    uint8_t mux = 0;

    int query(uint32_t command, uint32_t type, const void* in, size_t insize, void* out, size_t outsize) override {
        const uint8_t* p = static_cast<const uint8_t*>(in);
        std::vector<uint8_t> data(p, p + insize);
        data.resize(std::max<size_t>(insize, 128));
        if (record) calls.push_back({command, type, {p, p + insize}});

        uint8_t reply[128] = {};
        if (command == CMD_FOURZONE) {
            if (type == 2) std::memcpy(reply, table, 128);
            else if (type == 3) std::memcpy(table, data.data(), 128);
            else if (type == 4) reply[0] = lighting;
            else if (type == 5) lighting = data[0];
            else return BIOS_UNKNOWN_CMDTYPE;
        } else if (command == CMD_GAMING) {
            switch (type) {
            case 0x10: reply[0] = 2; break;
            case 0x11:
                if (victus) return BIOS_UNKNOWN_CMDTYPE;
                reply[2] = 0x0B; reply[3] = 0xB8; // 3000
                break;
            case 0x1A: profileByte = data[1]; break;
            case 0x21: std::memcpy(reply, gpuModes, 4); break;
            case 0x22: std::memcpy(gpuModes, data.data(), 4); break;
            case 0x23: reply[0] = temperature; break;
            case 0x26: reply[0] = maxFan; break;
            case 0x27: maxFan = data[0]; break;
            case 0x29: std::memcpy(powerLimits, data.data(), 4); break;
            case 0x2D:
                if (!victus) return BIOS_UNKNOWN_CMDTYPE;
                reply[0] = maxFan ? 58 : speed[0];
                reply[1] = maxFan ? 61 : speed[1];
                break;
            case 0x2E: speed[0] = data[0]; speed[1] = data[1]; break;
            case 0x2F: {
                const uint8_t rows[] = {2, 0, 20, 22, 30, 35, 37, 36, 57, 60, 48};
                std::memcpy(reply, rows, sizeof(rows));
                break;
            }
            case 0x28: reply[7] = muxSupported ? 0x0C : 0; break;
            default: return BIOS_UNKNOWN_CMDTYPE;
            }
        } else if (command == CMD_READ && type == 0x52) {
            if (!muxSupported) return BIOS_UNKNOWN_CMDTYPE;
            reply[0] = mux;
        } else if (command == 0x02 && type == 0x52) {
            if (!muxSupported) return BIOS_UNKNOWN_CMDTYPE;
            mux = data[0];
        } else if (command == CMD_READ && type == 0x0c) {
            reply[0] = 0xa5; reply[1] = 0x21;
        } else {
            return BIOS_UNKNOWN_COMMAND;
        }
        if (out && outsize) {
            std::memset(out, 0, outsize);
            std::memcpy(out, reply, std::min<size_t>(outsize, 128));
        }
        return 0;
    }
};

struct SimPlatform : IPlatform {
    std::string board = "8BB3", product = "OMEN by HP (simulated)";
    std::optional<int> acpi = 48, gpu = 45;
    std::optional<PowerMode> mode = PowerMode::Balanced;
    std::string boardName() override { return board; }
    std::string productName() override { return product; }
    std::optional<int> acpiTempC() override { return acpi; }
    std::optional<int> gpuTempC() override { return gpu; }
    std::optional<PowerMode> powerMode() override { return mode; }

    bool hasNvidia = true, hasIntegrated = true, nvidiaOn = true, refuseGpuChange = false;
    uint64_t boot = 1000000;
    std::vector<DisplayAdapter> displayAdapters() override {
        std::vector<DisplayAdapter> out;
        if (hasNvidia) out.push_back({true, nvidiaOn});
        if (hasIntegrated) out.push_back({false, true});
        return out;
    }
    bool setNvidiaEnabled(bool enabled) override {
        if (refuseGpuChange) return false;
        nvidiaOn = enabled;
        return true;
    }
    uint64_t bootTimeSeconds() override { return boot; }
};

struct MemStore : IStore {
    std::map<std::string, KeyValues> files;
    std::optional<KeyValues> load(const std::string& name) override {
        auto it = files.find(name);
        if (it == files.end()) return std::nullopt;
        return it->second;
    }
    bool save(const std::string& name, const KeyValues& values) override {
        files[name] = values;
        return true;
    }
};

} // namespace omen
