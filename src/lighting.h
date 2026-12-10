// SPDX-License-Identifier: GPL-3.0-only
// Four zone keyboard lighting and animations (omen_zones.c, omen_animations.c).
#pragma once
#include <cstdint>
#include <string>

#include "hal.h"
#include "parse.h"

namespace omen {

enum class Anim {
    Static, Breathing, Rainbow, Wave, Pulse, Chase, Sparkle, Candle, Aurora, Disco,
    Gradient, Spectrum, Count
};
const char* animName(Anim a);
std::optional<Anim> animFromName(std::string_view s);

constexpr uint64_t ANIM_INTERVAL_MS = 50;

// Pure frame generator, before brightness scaling.
Zones animFrame(Anim mode, int speed, uint64_t elapsedMs, const Zones& base, const Gradient& gradient);

class Lighting {
public:
    Lighting(IBios& bios, IStore& store) : bios_(bios), store_(store) {}

    // False if the firmware has no four zone table.
    bool init(bool brightnessLock, bool lightingOnBoot, uint64_t now);
    void tick(uint64_t now);
    void capture();             // before sleep
    void restore(uint64_t now); // after sleep
    void flush();               // write pending state

    bool available() const { return available_; }
    bool readZone(int zone, Color& out);
    bool setZone(int zone, const Color& c);
    bool setAll(const Color& c);
    int brightness() const { return brightness_; }
    bool setBrightness(int level);
    void setBrightnessLock(bool lock);
    bool brightnessLock() const { return brightnessLock_; }
    int lightingState(); // 1 on, 0 off, -1 error
    bool setLighting(bool on);

    Anim mode() const { return mode_; }
    void setMode(Anim mode, uint64_t now);
    int speed() const { return speed_; }
    void setSpeed(int speed, uint64_t now);
    const Gradient& gradient() const { return gradient_; }
    void setGradient(Gradient g);

private:
    bool readTable();
    bool writeZones(const Zones& colors, bool refresh); // applies brightness
    void load();
    void markDirty() { dirty_ = true; }

    IBios& bios_;
    IStore& store_;
    bool available_ = false;
    uint8_t table_[128] = {};
    Zones colors_{}; // configured colours, full brightness
    int brightness_ = 100;
    int litBrightness_ = 100;
    bool brightnessLock_ = false;
    bool lightingEnabled_ = true;
    Anim mode_ = Anim::Static;
    int speed_ = 1;
    Gradient gradient_;
    uint64_t animStart_ = 0, nextFrame_ = 0, nextPoll_ = 0;
    bool dirty_ = false;
};

} // namespace omen
