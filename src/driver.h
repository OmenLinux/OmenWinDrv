// SPDX-License-Identifier: GPL-3.0-only
// Thread safe front end. Attribute names match the Linux sysfs files under
// rgb_zones/ (no prefix) and fan/.
#pragma once
#include <mutex>
#include <optional>
#include <string>

#include "fan.h"
#include "gpu.h"
#include "hal.h"
#include "lighting.h"
#include "version.h"

namespace omen {

struct Reply {
    bool ok;
    std::string text; // value, or the error message
};

class Driver {
public:
    Driver(IBios& bios, IPlatform& platform, IStore& store)
        : bios_(bios), platform_(platform), store_(store), lighting_(bios, store), fan_(bios, platform, store),
          gpu_(bios, platform, store) {}

    void init(uint64_t now);
    void tick(uint64_t now);
    void shutdown();
    void suspend();
    void resume(uint64_t now);
    void powerSourceChanged();

    Reply read(const std::string& name);
    Reply write(const std::string& name, const std::string& value, uint64_t now);
    std::string status();

    // Firmware hotkey event. Returns "omen", "winlock" or nothing.
    std::optional<std::string> hotkey(uint32_t eventId, uint32_t eventData);

private:
    void resumeLocked(uint64_t now);

    IBios& bios_;
    IPlatform& platform_;
    IStore& store_;
    std::mutex mutex_;
    Lighting lighting_;
    Fan fan_;
    Gpu gpu_;
    KeyValues config_;
    bool followPowerMode_ = true;
    std::optional<PowerMode> lastPowerMode_;
    uint64_t lastTick_ = 0, nextPowerPoll_ = 0;
};

} // namespace omen
