// SPDX-License-Identifier: GPL-3.0-only
// Everything the driver logic needs from the machine. Real implementations are
// in bios_wmi.cpp / platform_win.cpp, fakes in sim.h.
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace omen {

// HP BIOS command groups (same values as the Linux driver).
constexpr uint32_t CMD_READ = 0x01;
constexpr uint32_t CMD_FOURZONE = 0x020009;
constexpr uint32_t CMD_GAMING = 0x020008;

constexpr int BIOS_UNKNOWN_COMMAND = 0x03;
constexpr int BIOS_UNKNOWN_CMDTYPE = 0x04;
constexpr int BIOS_INVALID_PARAMETERS = 0x05;

struct IBios {
    virtual ~IBios() = default;
    // 0 on success, >0 is the BIOS return code, <0 means the call itself failed.
    // On success `out` holds the reply, zero padded to `outsize`.
    virtual int query(uint32_t command, uint32_t commandType, const void* in,
                      size_t insize, void* out, size_t outsize) = 0;
};

enum class PowerMode { Efficiency, Balanced, Performance };

// A PCI display adapter that is present. `enabled` is false once disabled.
struct DisplayAdapter {
    bool nvidia;
    bool enabled;
};

struct IPlatform {
    virtual ~IPlatform() = default;
    virtual std::string boardName() = 0;
    virtual std::string productName() = 0;
    virtual std::optional<int> acpiTempC() = 0;
    virtual std::optional<int> gpuTempC() = 0;
    virtual std::optional<PowerMode> powerMode() = 0;
    virtual std::vector<DisplayAdapter> displayAdapters() = 0;
    // Enables or disables the NVIDIA adapter, persistently. False if refused.
    virtual bool setNvidiaEnabled(bool enabled) = 0;
    virtual uint64_t bootTimeSeconds() = 0; // identifies the current boot
};

using KeyValues = std::map<std::string, std::string>;

struct IStore {
    virtual ~IStore() = default;
    virtual std::optional<KeyValues> load(const std::string& name) = 0;
    virtual bool save(const std::string& name, const KeyValues& values) = 0;
};

void logf(const char* fmt, ...);

} // namespace omen
