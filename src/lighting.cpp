// SPDX-License-Identifier: GPL-3.0-only
#include "lighting.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace omen {
namespace {

constexpr uint32_t COLOR_GET = 2, COLOR_SET = 3, BRIGHT_GET = 4, BRIGHT_SET = 5;
constexpr uint8_t LIGHTING_ON = 228, LIGHTING_OFF = 100;
constexpr size_t ZONE_OFFSET = 25;

const char* const NAMES[] = {"static", "breathing", "rainbow", "wave",   "pulse",    "chase",
                             "sparkle", "candle",   "aurora",  "disco",  "gradient", "spectrum"};

int lutSin(uint64_t deg) {
    return int(std::lround(std::sin(double(deg % 360) * 3.14159265358979323846 / 180.0) * 100.0));
}

Color scale(const Color& c, int pct) {
    return {uint8_t(c.r * pct / 100), uint8_t(c.g * pct / 100), uint8_t(c.b * pct / 100)};
}

Color hsv(int h, int s, int v) {
    int c = v * s / 100;
    int x = c * (60 - std::abs((h % 120) - 60)) / 60;
    int m = v - c;
    int r = 0, g = 0, b = 0;
    if (h < 60) { r = c; g = x; }
    else if (h < 120) { r = x; g = c; }
    else if (h < 180) { g = c; b = x; }
    else if (h < 240) { g = x; b = c; }
    else if (h < 300) { r = x; b = c; }
    else { r = c; b = x; }
    return {uint8_t((r + m) * 255 / 100), uint8_t((g + m) * 255 / 100), uint8_t((b + m) * 255 / 100)};
}

Color wheel(unsigned pos) {
    uint8_t f = uint8_t(pos & 0xFF), inv = uint8_t(255 - f);
    switch (pos >> 8) {
    case 0: return {255, f, 0};
    case 1: return {inv, 255, 0};
    case 2: return {0, 255, f};
    case 3: return {0, inv, 255};
    case 4: return {f, 0, 255};
    default: return {255, 0, inv};
    }
}

} // namespace

const char* animName(Anim a) { return NAMES[int(a)]; }

std::optional<Anim> animFromName(std::string_view s) {
    std::string t = trim(s);
    for (int i = 0; i < int(Anim::Count); i++)
        if (t == NAMES[i]) return Anim(i);
    return std::nullopt;
}

Zones animFrame(Anim mode, int speed, uint64_t elapsed, const Zones& base, const Gradient& gradient) {
    Zones out = base;
    speed = std::clamp(speed, 1, 10);
    auto period = [speed](uint64_t ms) { return std::max<uint64_t>(1, ms / speed); };

    switch (mode) {
    case Anim::Breathing: {
        uint64_t c = period(2000);
        int level = 50 + 50 * lutSin(360 * (elapsed % c) / c) / 100;
        for (auto& z : out) z = scale(z, level);
        break;
    }
    case Anim::Rainbow: {
        uint64_t c = period(3000);
        for (int i = 0; i < ZONE_COUNT; i++)
            out[i] = hsv(int((360 * (elapsed % c) / c + i * 90) % 360), 100, 100);
        break;
    }
    case Anim::Wave: {
        uint64_t c = period(2000);
        for (int i = 0; i < ZONE_COUNT; i++) {
            uint64_t wp = ((elapsed % c) * 4 / c + i) % 4;
            out[i] = scale(base[i], 30 + 70 * (100 + lutSin(360 * wp / 4)) / 200);
        }
        break;
    }
    case Anim::Pulse: {
        uint64_t c = period(1500);
        int level = 20 + 80 * (100 + lutSin(360 * (elapsed % c) / c)) / 200;
        for (auto& z : out) z = scale(z, level);
        break;
    }
    case Anim::Chase: {
        uint64_t c = period(1200);
        int active = int((elapsed % c) * ZONE_COUNT / c);
        const Color& b = base[0];
        for (int i = 0; i < ZONE_COUNT; i++)
            out[i] = i == active ? b : Color{uint8_t(b.r / 6), uint8_t(b.g / 6), uint8_t(b.b / 6)};
        break;
    }
    case Anim::Sparkle: {
        uint64_t c = period(3000);
        const Color& b = base[0];
        for (int i = 0; i < ZONE_COUNT; i++) {
            bool lit = (elapsed + uint64_t(i) * 800) % c < c / 8;
            out[i] = lit ? Color{255, 255, 255}
                         : Color{uint8_t(b.r / 8), uint8_t(b.g / 8), uint8_t(b.b / 8)};
        }
        break;
    }
    case Anim::Candle: {
        uint64_t c = period(100);
        for (int i = 0; i < ZONE_COUNT; i++) {
            uint64_t flicker = (elapsed % c + uint64_t(i) * 500) % c;
            out[i] = scale({255, 150, 50}, 60 + int(40 * flicker / c));
        }
        break;
    }
    case Anim::Aurora: {
        uint64_t c = period(4000);
        for (int i = 0; i < ZONE_COUNT; i++) {
            uint64_t wp = ((elapsed % c) * 2 + uint64_t(i) * 1000) % c;
            out[i] = scale({20, 200, 180}, 30 + 70 * (100 + lutSin(360 * wp / c)) / 200);
        }
        break;
    }
    case Anim::Disco: {
        uint64_t c = period(300);
        if (elapsed % c < c / 2)
            out = {Color{255, 0, 0}, Color{0, 255, 0}, Color{0, 0, 255}, Color{255, 0, 255}};
        else
            out = Zones{};
        break;
    }
    case Anim::Gradient: {
        int64_t step = int64_t(period(3000));
        for (const auto& g : gradient) {
            if (g.colors.empty()) continue;
            int64_t pos = int64_t(elapsed % (uint64_t(step) * g.colors.size()));
            size_t a = size_t(pos / step), b = (a + 1) % g.colors.size();
            int64_t frac = pos - int64_t(a) * step;
            auto lerp = [&](int x, int y) { return uint8_t(x + (y - x) * frac / step); };
            Color mix{lerp(g.colors[a].r, g.colors[b].r), lerp(g.colors[a].g, g.colors[b].g),
                      lerp(g.colors[a].b, g.colors[b].b)};
            for (int i = 0; i < ZONE_COUNT; i++)
                if (g.zoneMask & (1u << i)) out[i] = mix;
        }
        break;
    }
    case Anim::Spectrum: {
        uint64_t c = 40000 / uint64_t(speed + 1);
        Color col = wheel(unsigned(1536 * (elapsed % c) / c));
        for (auto& z : out) z = col;
        break;
    }
    default:
        break;
    }
    return out;
}

bool Lighting::readTable() {
    return bios_.query(CMD_FOURZONE, COLOR_GET, table_, sizeof(table_), table_, sizeof(table_)) == 0;
}

// The Linux driver does a read and a write per zone. All four live in one
// table, so this writes it once.
bool Lighting::writeZones(const Zones& colors, bool refresh) {
    if (!available_) return false;
    if (refresh && !readTable()) return false;
    uint8_t next[sizeof(table_)];
    std::memcpy(next, table_, sizeof(next));
    for (int i = 0; i < ZONE_COUNT; i++) {
        Color c = scale(colors[i], brightness_);
        next[ZONE_OFFSET + i * 3] = c.r;
        next[ZONE_OFFSET + i * 3 + 1] = c.g;
        next[ZONE_OFFSET + i * 3 + 2] = c.b;
    }
    // Animation frames that change nothing need no firmware call.
    if (!refresh && std::memcmp(next, table_, sizeof(next)) == 0) return true;
    uint8_t reply[sizeof(table_)];
    if (bios_.query(CMD_FOURZONE, COLOR_SET, next, sizeof(next), reply, sizeof(reply)) != 0) return false;
    std::memcpy(table_, next, sizeof(next));
    return true;
}

bool Lighting::init(bool brightnessLock, bool lightingOnBoot, uint64_t now) {
    brightnessLock_ = brightnessLock;
    available_ = readTable();
    if (!available_) return false;
    for (int i = 0; i < ZONE_COUNT; i++)
        colors_[i] = {table_[ZONE_OFFSET + i * 3], table_[ZONE_OFFSET + i * 3 + 1],
                      table_[ZONE_OFFSET + i * 3 + 2]};
    load(); // saved colours win over what the hardware had
    if (brightnessLock_ && brightness_ == 0) brightness_ = 100;
    if (brightness_ > 0) litBrightness_ = brightness_;

    if (mode_ == Anim::Static) writeZones(colors_, true);
    animStart_ = nextFrame_ = now;
    setLighting(lightingOnBoot && brightness_ > 0);
    return true;
}

void Lighting::tick(uint64_t now) {
    if (!available_) return;
    if (mode_ != Anim::Static && now >= nextFrame_) {
        nextFrame_ = now + ANIM_INTERVAL_MS;
        writeZones(animFrame(mode_, speed_, now - animStart_, colors_, gradient_), false);
    }
    // Fn-F4 is handled by the EC and never reaches the OS. Remember its state
    // for sleep paths that send no suspend notification (Modern Standby).
    if (now >= nextPoll_) {
        nextPoll_ = now + 5000;
        capture();
    }
    flush();
}

void Lighting::capture() {
    int state = lightingState();
    if (state >= 0) lightingEnabled_ = state > 0;
}

void Lighting::restore(uint64_t now) {
    if (!available_) return;
    if (lightingEnabled_ && brightness_ == 0 && litBrightness_ > 0) brightness_ = litBrightness_;
    if (mode_ == Anim::Static) writeZones(colors_, true);
    else readTable(); // the EC may have dropped it
    setLighting(lightingEnabled_);
    nextFrame_ = now;
    nextPoll_ = now + 5000;
    markDirty();
}

bool Lighting::readZone(int zone, Color& out) {
    if (!available_ || zone < 0 || zone >= ZONE_COUNT || !readTable()) return false;
    out = {table_[ZONE_OFFSET + zone * 3], table_[ZONE_OFFSET + zone * 3 + 1],
           table_[ZONE_OFFSET + zone * 3 + 2]};
    return true;
}

bool Lighting::setZone(int zone, const Color& c) {
    if (!available_ || zone < 0 || zone >= ZONE_COUNT) return false;
    colors_[zone] = c;
    mode_ = Anim::Static;
    markDirty();
    return writeZones(colors_, true);
}

bool Lighting::setAll(const Color& c) {
    if (!available_) return false;
    colors_.fill(c);
    mode_ = Anim::Static;
    markDirty();
    return writeZones(colors_, true);
}

bool Lighting::setBrightness(int level) {
    if (!available_) return false;
    brightness_ = std::clamp(level, 0, 100);
    litBrightness_ = brightness_;
    markDirty();
    // A running animation scales its next frame itself.
    return mode_ != Anim::Static || writeZones(colors_, true);
}

void Lighting::setBrightnessLock(bool lock) {
    brightnessLock_ = lock;
    if (lock && brightness_ == 0) setBrightness(100);
}

int Lighting::lightingState() {
    uint8_t state[4] = {};
    if (bios_.query(CMD_FOURZONE, BRIGHT_GET, state, sizeof(state), state, sizeof(state)) != 0) return -1;
    return state[0] == LIGHTING_ON;
}

bool Lighting::setLighting(bool on) {
    uint8_t state[4] = {on ? LIGHTING_ON : LIGHTING_OFF, 0, 0, 0};
    if (bios_.query(CMD_FOURZONE, BRIGHT_SET, state, sizeof(state), nullptr, 0) != 0) return false;
    lightingEnabled_ = on;
    return true;
}

void Lighting::setMode(Anim mode, uint64_t now) {
    mode_ = mode;
    animStart_ = nextFrame_ = now;
    writeZones(colors_, true);
    markDirty();
}

void Lighting::setSpeed(int speed, uint64_t now) {
    speed_ = std::clamp(speed, 1, 10);
    animStart_ = nextFrame_ = now;
    markDirty();
}

void Lighting::setGradient(Gradient g) {
    gradient_ = std::move(g);
    markDirty();
}

void Lighting::load() {
    auto kv = store_.load("state");
    if (!kv) return;
    auto get = [&](const char* k) { return (*kv)[k]; };
    if (auto m = animFromName(get("mode"))) mode_ = *m;
    if (auto v = parseUint(get("speed"), 10); v && *v >= 1) speed_ = int(*v);
    if (auto v = parseUint(get("brightness"), 100)) brightness_ = int(*v);
    for (int i = 0; i < ZONE_COUNT; i++)
        if (auto c = parseColor(get(("zone" + std::to_string(i)).c_str()))) colors_[i] = *c;
    if (auto g = parseGradient(get("gradient"))) gradient_ = *g;
}

void Lighting::flush() {
    if (!dirty_) return;
    dirty_ = false;
    KeyValues kv{{"mode", animName(mode_)},
                 {"speed", std::to_string(speed_)},
                 {"brightness", std::to_string(brightness_)},
                 {"gradient", formatGradient(gradient_)}};
    for (int i = 0; i < ZONE_COUNT; i++) kv["zone" + std::to_string(i)] = colorHex(colors_[i]);
    if (!store_.save("state", kv)) logf("could not save lighting state");
}

} // namespace omen
