// SPDX-License-Identifier: GPL-3.0-only
#include "driver.h"

namespace omen {
namespace {

Reply ok(std::string v = {}) { return {true, std::move(v)}; }
Reply fail(std::string e) { return {false, std::move(e)}; }
Reply from(const std::string& error) { return error.empty() ? ok() : fail(error); }

int zoneIndex(const std::string& name) {
    if (name.size() == 6 && name.compare(0, 5, "zone0") == 0 && name[5] >= '0' && name[5] <= '3')
        return name[5] - '0';
    return -1;
}

} // namespace

void Driver::init(uint64_t now) {
    std::lock_guard lock(mutex_);
    auto loaded = store_.load("config");
    config_ = loaded.value_or(KeyValues{});
    auto flag = [&](const char* key, bool def) {
        auto it = config_.find(key);
        bool value = it == config_.end() ? def : parseBool(it->second).value_or(def);
        config_[key] = value ? "1" : "0";
        return value;
    };
    bool lockBrightness = flag("brightness_lock", false);
    bool onBoot = flag("lighting_on_boot", true);
    followPowerMode_ = flag("follow_windows_power_mode", true);
    FanConfig fanCfg;
    fanCfg.autoPresetCurves = flag("auto_preset_curves", false);
    std::string speed0 = trim(config_.count("fan_speed0_auto") ? config_["fan_speed0_auto"] : "-1");
    fanCfg.speed0Auto = speed0 == "0" ? 0 : speed0 == "1" ? 1 : -1;
    config_["fan_speed0_auto"] = std::to_string(fanCfg.speed0Auto);
    store_.save("config", config_);

    if (!lighting_.init(lockBrightness, onBoot, now)) logf("four zone lighting not available");
    fan_.init(fanCfg, now);
    if (!fan_.available()) logf("fan interface not available");
    gpu_.init();
    lastPowerMode_ = platform_.powerMode();
    lastTick_ = now;
}

void Driver::tick(uint64_t now) {
    std::lock_guard lock(mutex_);
    // A long gap means the machine slept without telling us.
    if (now > lastTick_ + 10000) resumeLocked(now);
    lastTick_ = now;

    lighting_.tick(now);
    fan_.tick(now);

    if (followPowerMode_ && fan_.available() && !fan_.learning() && now >= nextPowerPoll_) {
        nextPowerPoll_ = now + 2000;
        auto mode = platform_.powerMode();
        if (mode && lastPowerMode_ && *mode != *lastPowerMode_) {
            const char* name = *mode == PowerMode::Efficiency ? "silent"
                               : *mode == PowerMode::Performance ? "performance"
                                                                 : "normal";
            std::string error = fan_.setProfile(name, now);
            if (!error.empty()) logf("following the Windows power mode: %s", error.c_str());
        }
        if (mode) lastPowerMode_ = mode;
    }
}

void Driver::shutdown() {
    std::lock_guard lock(mutex_);
    lighting_.flush();
    fan_.shutdown();
}

void Driver::suspend() {
    std::lock_guard lock(mutex_);
    lighting_.capture();
    lighting_.flush();
}

void Driver::resumeLocked(uint64_t now) {
    lighting_.restore(now);
    fan_.resume(now);
}

void Driver::resume(uint64_t now) {
    std::lock_guard lock(mutex_);
    lastTick_ = now;
    resumeLocked(now);
}

void Driver::powerSourceChanged() {
    std::lock_guard lock(mutex_);
    fan_.powerSourceChanged();
}

std::string Driver::status() {
    std::lock_guard lock(mutex_);
    return std::string("rgb=") + (lighting_.available() ? "1" : "0") + " fan=" + (fan_.available() ? "1" : "0") +
           " version=" + DRIVER_VERSION;
}

Reply Driver::read(const std::string& name) {
    std::lock_guard lock(mutex_);
    if (name == "gpu/status") return ok(gpu_.status());
    if (name.rfind("fan/", 0) == 0) {
        if (!fan_.available()) return fail("fan interface not available");
        std::string a = name.substr(4);
        auto number = [](int v) { return ok(v < 0 ? "n/a" : std::to_string(v)); };
        if (a == "cpu_fan_rpm") return number(fan_.rpm(0));
        if (a == "gpu_fan_rpm") return number(fan_.rpm(1));
        if (a == "max_rpm") return ok(fan_.maxRpmText());
        if (a == "max_fan") return ok(std::to_string(fan_.maxFan()));
        if (a == "thermal_profile") return ok(fan_.profile());
        if (a == "fan_curve") return ok(fan_.curveText());
        if (a == "gpu_fan_curve") return ok(fan_.gpuCurveText());
        if (a == "fan_curve_enable") return ok(fan_.curveEnabled() ? "1" : "0");
        if (a == "fan_temp_zone") return ok(fan_.tempZone());
        if (a == "gpu_fan_temp_zone") return ok(fan_.gpuTempZone());
        if (a == "power_limits") return ok(fan_.powerLimitsText());
        // Windows only: what the fan curve sees, for the GUI's readouts.
        if (a == "cpu_temp") return number(fan_.temperature(fan_.tempZone() == "(auto)" ? "" : fan_.tempZone()).value_or(-1));
        if (a == "gpu_temp") return number(fan_.temperature("gpu").value_or(-1));
        return fail("no such attribute");
    }

    if (name == "mute_led" || name == "mute_state")
        return fail("the Windows audio driver handles the mute LED");
    if (!lighting_.available()) return fail("keyboard lighting not available");
    int zone = name == "all" ? 0 : zoneIndex(name);
    if (zone >= 0) {
        Color c;
        if (!lighting_.readZone(zone, c)) return fail("could not read the keyboard");
        std::string hex = colorHex(c);
        for (char& ch : hex) ch = char(tolower(static_cast<unsigned char>(ch)));
        return ok("#" + hex);
    }
    if (name == "brightness") return ok(std::to_string(lighting_.brightness()));
    if (name == "brightness_lock") return ok(lighting_.brightnessLock() ? "1" : "0");
    if (name == "animation_mode") return ok(animName(lighting_.mode()));
    if (name == "animation_speed") return ok(std::to_string(lighting_.speed()));
    if (name == "gradient_config") return ok(formatGradient(lighting_.gradient()));
    if (name == "lighting") {
        int state = lighting_.lightingState();
        return state < 0 ? fail("could not read the lighting state") : ok(std::to_string(state));
    }
    return fail("no such attribute");
}

Reply Driver::write(const std::string& name, const std::string& raw, uint64_t now) {
    std::lock_guard lock(mutex_);
    std::string value = trim(raw);

    if (name == "gpu/mode") {
        auto result = gpu_.setMode(value);
        return {result.ok, result.text};
    }

    if (name.rfind("fan/", 0) == 0) {
        if (!fan_.available()) return fail("fan interface not available");
        std::string a = name.substr(4);
        if (a == "max_fan" || a == "fan_curve_enable") {
            if (value != "0" && value != "1") return fail("expected 0 or 1");
            bool on = value == "1";
            return from(a == "max_fan" ? fan_.setMaxFan(on, now) : fan_.setCurveEnabled(on, now));
        }
        if (a == "thermal_profile") return from(fan_.setProfile(value, now));
        if (a == "fan_curve") return from(fan_.setCurve(value, now));
        if (a == "gpu_fan_curve") return from(fan_.setGpuCurve(value, now));
        if (a == "fan_temp_zone") return from(fan_.setTempZone(value));
        if (a == "gpu_fan_temp_zone") return from(fan_.setGpuTempZone(value));
        if (a == "power_limits") return from(fan_.setPowerLimits(value));
        return fail("no such writable attribute");
    }

    if (name == "mute_led" || name == "mute_state")
        return fail("the Windows audio driver handles the mute LED");
    if (!lighting_.available()) return fail("keyboard lighting not available");
    auto hw = [](bool done) { return done ? ok() : fail("the firmware call failed"); };

    int zone = zoneIndex(name);
    if (zone >= 0 || name == "all") {
        auto c = parseColor(value);
        if (!c) return fail("expected a RRGGBB color");
        return hw(zone >= 0 ? lighting_.setZone(zone, *c) : lighting_.setAll(*c));
    }
    if (name == "brightness") {
        auto v = parseUint(value, 1000000);
        if (!v) return fail("expected 0-100");
        return hw(lighting_.setBrightness(int(*v > 100 ? 100 : *v)));
    }
    if (name == "brightness_lock" || name == "lighting") {
        auto v = parseBool(value);
        if (!v) return fail("expected 0 or 1");
        if (name == "lighting") return hw(lighting_.setLighting(*v));
        lighting_.setBrightnessLock(*v);
        config_["brightness_lock"] = *v ? "1" : "0";
        store_.save("config", config_);
        return ok();
    }
    if (name == "animation_mode") {
        auto m = animFromName(value);
        if (!m) return fail("unknown animation mode");
        lighting_.setMode(*m, now);
        return ok();
    }
    if (name == "animation_speed") {
        auto v = parseUint(value, 10);
        if (!v || *v < 1) return fail("expected 1-10");
        lighting_.setSpeed(int(*v), now);
        return ok();
    }
    if (name == "gradient_config") {
        auto g = parseGradient(value);
        if (!g) return fail("invalid gradient config");
        lighting_.setGradient(*g);
        return ok();
    }
    return fail("no such writable attribute");
}

std::optional<std::string> Driver::hotkey(uint32_t eventId, uint32_t eventData) {
    constexpr uint32_t OMEN_KEY = 0x21a5, WIN_LOCK_ON = 0x21a4, WIN_LOCK_OFF = 0x121a4;
    constexpr uint32_t HOTKEY_QUERY = 0x0c;
    if (eventId != 0x4 && eventId != 0x1d) return std::nullopt;

    uint32_t code = eventData;
    if (!code) {
        std::lock_guard lock(mutex_);
        uint32_t value = 0;
        if (bios_.query(CMD_READ, HOTKEY_QUERY, &value, sizeof(value), &value, sizeof(value)) == 0) code = value;
        if (!code && eventId == 0x4) code = WIN_LOCK_ON;
    }
    if (code == OMEN_KEY) return "omen";
    if (code == WIN_LOCK_ON || code == WIN_LOCK_OFF) return "winlock";
    return std::nullopt;
}

} // namespace omen
