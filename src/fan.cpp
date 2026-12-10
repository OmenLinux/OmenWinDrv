// SPDX-License-Identifier: GPL-3.0-only
// Port of omen_fan.c. The kernel's locks and work items become a single
// tick() driven by the caller, who also serialises all entry points.
//
// Some boards' EC fans ignore the thermal mode, so fan curves are driven from
// software. The EC drops user defined speeds 120 s after the last command,
// which also means a crashed service cannot leave the fans stuck.
#include "fan.h"

#include <algorithm>
#include <cstring>

namespace omen {
namespace {

enum Query : uint32_t {
    GM_FAN_COUNT = 0x10,
    GM_FAN_SPEED_GET = 0x11,
    GM_SET_PERFORMANCE_MODE = 0x1A,
    GM_GET_GPU_THERMAL_MODES = 0x21,
    GM_SET_GPU_THERMAL_MODES = 0x22,
    GM_TEMPERATURE_GET = 0x23,
    GM_FAN_SPEED_MAX_GET = 0x26,
    GM_FAN_SPEED_MAX_SET = 0x27,
    GM_SET_POWER_LIMITS = 0x29,
    GM_VICTUS_FAN_SPEED_GET = 0x2D,
    GM_VICTUS_FAN_SPEED_SET = 0x2E,
    GM_VICTUS_FAN_TABLE_GET = 0x2F,
};

constexpr uint8_t V0_DEFAULT = 0x00, V0_PERFORMANCE = 0x01;
constexpr uint8_t V1_DEFAULT = 0x30, V1_PERFORMANCE = 0x31;
constexpr uint8_t SPEED_AUTO = 0, NO_CHANGE = 0xFF;
// Firmware drops a manual fan setting after a while. The Linux driver refreshes
// every 85 s, but some laptops give up after about 20 s.
constexpr uint64_t KEEPALIVE_MS = 8000, CURVE_POLL_MS = 1500;
constexpr int HYSTERESIS_C = 3;

// Boards whose EC takes fan speed 0 as a literal stop.
const char* const SPEED0_STOPS_BOARDS[] = {"8E35"};

// Boards on which the PL1/PL2 "default" (0/0) request is safe. Other firmware
// may apply it literally and set the package limits to 0 W.
const char* const PL_DEFAULT_BOARDS[] = {
    "8A3D", "8A44", "8A4D", "8B2F", "8BA9", "8BAA", "8BAB", "8BB3", "8BBE", "8BC2", "8BCA",
    "8BCD", "8BD4", "8BD5", "8C76", "8C77", "8C78", "8C99", "8C9C", "8D26", "8D3F", "8D40",
    "8D41", "8D42", "8D87", "8D88", "8DD0", "8DD6", "8DE1", "8E35", "8F1C"};

bool isProfile(const std::string& n) { return n == "silent" || n == "normal" || n == "performance"; }

bool learnedValid(int v) { return v >= 1000 && v <= 20000; }

int percentForTemp(const Curve& c, int t) {
    if (c.size() < 2) return -1;
    if (t <= c.front().temp) return c.front().pct;
    if (t >= c.back().temp) return c.back().pct;
    for (size_t i = 0; i + 1 < c.size(); i++) {
        if (t >= c[i + 1].temp) continue;
        int den = c[i + 1].temp - c[i].temp;
        if (den <= 0) return c[i].pct;
        return std::clamp(c[i].pct + (t - c[i].temp) * (c[i + 1].pct - c[i].pct) / den, 0, 100);
    }
    return c.back().pct;
}

// Ramp up at once; ramp down only once the curve at (temp + band) is lower too.
int withHysteresis(const Curve& c, int& last, int t) {
    int now = percentForTemp(c, t);
    if (now < 0) return 0;
    if (last < 0 || now > last) return last = now;
    int cool = percentForTemp(c, t + HYSTERESIS_C);
    if (cool < last) last = cool;
    return last;
}

} // namespace

bool Fan::gamingQuery(uint32_t type, const void* in, size_t insize, void* out, size_t outsize) {
    return bios_.query(CMD_GAMING, type, in, insize, out, outsize) == 0;
}

void Fan::detectIface() {
    uint8_t idx = 0, big[128] = {}, small[4] = {};
    if (gamingQuery(GM_VICTUS_FAN_SPEED_GET, &idx, 1, big, sizeof(big))) iface_ = Iface::VictusS;
    else if (gamingQuery(GM_FAN_SPEED_GET, &idx, 1, small, sizeof(small))) iface_ = Iface::Classic;
    else iface_ = Iface::None;
}

// 2 byte header, then {cpu rpm/100, gpu rpm/100, noise dB} rows up to an all
// zero row.
bool Fan::loadFanTable() {
    uint8_t data[128] = {};
    uint8_t in[4] = {};
    if (!gamingQuery(GM_VICTUS_FAN_TABLE_GET, in, sizeof(in), data, sizeof(data))) return false;
    int minCpu = 255, maxCpu = 0, minGpu = 255, maxGpu = 0;
    bool have = false;
    for (size_t off = 2; off + 3 <= sizeof(data); off += 3) {
        uint8_t cpu = data[off], gpu = data[off + 1], noise = data[off + 2];
        if (!cpu && !gpu && !noise) break;
        if (!cpu) continue;
        if (!have) {
            gpuDelta_ = int(gpu) - int(cpu);
            have = true;
        }
        minCpu = std::min<int>(minCpu, cpu);
        maxCpu = std::max<int>(maxCpu, cpu);
        if (gpu) {
            minGpu = std::min<int>(minGpu, gpu);
            maxGpu = std::max<int>(maxGpu, gpu);
        }
    }
    if (!have) return false;
    tblMin_ = uint8_t(minCpu);
    tblMax_ = uint8_t(maxCpu);
    gpuTblMin_ = uint8_t(maxGpu ? minGpu : minCpu);
    gpuTblMax_ = uint8_t(maxGpu ? maxGpu : maxCpu);
    return tableValid_ = true;
}

bool Fan::speed0IsAuto() const {
    if (cfg_.speed0Auto >= 0) return cfg_.speed0Auto != 0;
    std::string board = platform_.boardName();
    for (const char* b : SPEED0_STOPS_BOARDS)
        if (board == b) return false;
    return true;
}

bool Fan::useOmenV1() const {
    return platform_.boardName() == "8BB3" || platform_.productName().find("OMEN") != std::string::npos;
}

bool Fan::plDefaultSupported() const {
    std::string board = platform_.boardName();
    for (const char* b : PL_DEFAULT_BOARDS)
        if (board == b) return true;
    return false;
}

int Fan::userDefineTrigger() {
    uint8_t idx = 0, out[4] = {};
    return gamingQuery(GM_FAN_COUNT, &idx, 1, out, sizeof(out)) ? out[0] : -1;
}

int Fan::writeProfileByte(const std::string& name) {
    bool v1 = useOmenV1() || iface_ != Iface::VictusS;
    uint8_t primary, fallback;
    if (name == "performance") {
        primary = v1 ? V1_PERFORMANCE : V0_PERFORMANCE;
        fallback = v1 ? V0_PERFORMANCE : V1_PERFORMANCE;
    } else {
        primary = v1 ? V1_DEFAULT : V0_DEFAULT;
        fallback = v1 ? V0_DEFAULT : V1_DEFAULT;
    }
    userDefineTrigger();
    uint8_t buf[2] = {0xFF, primary};
    int ret = bios_.query(CMD_GAMING, GM_SET_PERFORMANCE_MODE, buf, sizeof(buf), nullptr, 0);
    if (ret == BIOS_INVALID_PARAMETERS) {
        buf[1] = fallback;
        ret = bios_.query(CMD_GAMING, GM_SET_PERFORMANCE_MODE, buf, sizeof(buf), nullptr, 0);
    }
    return ret;
}

void Fan::gpuModesForProfile(const std::string& name) {
    if (!gpuModesSupported_) return;
    uint8_t modes[4] = {}; // ctgp, ppab, dstate, slowdown temperature
    int ret = bios_.query(CMD_GAMING, GM_GET_GPU_THERMAL_MODES, modes, sizeof(modes), modes, sizeof(modes));
    if (ret == 0) {
        // PPAB stays on for silent: turning it off disables zero RPM on
        // several boards, which makes the quiet profile louder.
        modes[0] = name == "performance";
        modes[1] = 1;
        modes[2] = 1;
        ret = bios_.query(CMD_GAMING, GM_SET_GPU_THERMAL_MODES, modes, sizeof(modes), nullptr, 0);
    }
    if (ret == BIOS_UNKNOWN_CMDTYPE || ret == BIOS_UNKNOWN_COMMAND) gpuModesSupported_ = false;
}

// 0 on success, 1 if this board must not be sent "default", -1 on failure.
int Fan::setCpuLimits(int pl1, int pl2) {
    if (pl2 < pl1 || pl1 >= NO_CHANGE || pl2 >= NO_CHANGE) return -1;
    if (pl1 == 0 && pl2 == 0 && !plDefaultSupported()) return 1;
    uint8_t data[4] = {uint8_t(pl1), uint8_t(pl2), NO_CHANGE, NO_CHANGE};
    int ret = bios_.query(CMD_GAMING, GM_SET_POWER_LIMITS, data, sizeof(data), nullptr, 0);
    if (ret == BIOS_UNKNOWN_CMDTYPE || ret == BIOS_UNKNOWN_COMMAND) plSupported_ = false;
    if (ret != 0) return -1;
    pl1_ = pl1;
    pl2_ = pl2;
    plKnown_ = true;
    return 0;
}

// 0% is zero RPM, 100% the measured hardware maximum.
void Fan::presetCurve(const std::string& name) {
    if (name == "silent") cpu_.points = {{50, 0}, {60, 20}, {70, 35}, {85, 50}, {95, 65}};
    else if (name == "normal") cpu_.points = {{45, 0}, {55, 28}, {68, 55}, {82, 78}, {98, 95}};
    else if (name == "performance") cpu_.points = {{40, 0}, {50, 45}, {62, 68}, {76, 88}, {92, 100}};
}

bool Fan::workerNeeded() const {
    if (maxManual_) return false;
    return (curveEnabled_ && canOverride()) || maxAuto_;
}

void Fan::schedule(uint64_t now) {
    if (workerNeeded()) nextCurve_ = now + 1;
}

void Fan::resetHysteresis() {
    cpu_.lastPct = gpu_.lastPct = -1;
    lastSpdValid_ = false;
}

void Fan::afterProfile(const std::string& name, uint64_t now) {
    bool hadOverride = curveEnabled_;
    if (!cpu_.userSaved) {
        presetCurve(name);
        curveEnabled_ = cfg_.autoPresetCurves;
    }
    bool keep = curveEnabled_ && !maxManual_ && canOverride();
    resetHysteresis();
    if (hadOverride && !keep && !maxState_ && iface_ == Iface::VictusS) releaseToEc();
    schedule(now);
    persist();
}

std::string Fan::setProfile(const std::string& name, uint64_t now) {
    if (!isProfile(name)) return "profile must be silent, normal or performance";
    if (learning()) return "busy measuring fan speeds, try again shortly";
    if (writeProfileByte(name) != 0) return "firmware refused the thermal profile";
    gpuModesForProfile(name);
    if (plSupported_) setCpuLimits(0, 0);
    profile_ = name;
    afterProfile(name, now);
    return {};
}

uint8_t Fan::speedForPct(int pct, int learned, uint8_t tmin, uint8_t tmax) const {
    if (pct <= 0) return speed0IsAuto() ? SPEED_AUTO : tmin;
    if (pct >= 100) return tmax;
    int byte;
    if (learnedValid(learned)) byte = (learned * pct / 100 + 50) / 100;
    else if (tmax <= tmin) return tmin;
    else byte = tmin + pct * (tmax - tmin) / 100;
    return uint8_t(std::clamp<int>(byte, tmin, std::max(tmin, tmax)));
}

bool Fan::setSpeedPair(uint8_t cpu, uint8_t gpu) {
    if (iface_ != Iface::VictusS || userDefineTrigger() < 0) return false;
    uint32_t off = 0;
    gamingQuery(GM_FAN_SPEED_MAX_SET, &off, sizeof(off));
    uint8_t speeds[2] = {cpu, gpu};
    return gamingQuery(GM_VICTUS_FAN_SPEED_SET, speeds, sizeof(speeds));
}

bool Fan::releaseToEc() {
    if (iface_ != Iface::VictusS || maxState_) return true;
    lastSpdValid_ = false;
    if (speed0IsAuto()) return setSpeedPair(SPEED_AUTO, SPEED_AUTO);
    // 0 would stop the fans here; re-applying the profile leaves manual mode.
    if (writeProfileByte(profile_) != 0) {
        logf("returning the fans to the EC through the %s profile failed", profile_.c_str());
        return false;
    }
    return true;
}

void Fan::restoreEc(uint64_t now) {
    curveEnabled_ = false;
    resetHysteresis();
    nextCurve_ = 0;
    releaseToEc();
    if (!cpu_.userSaved) presetCurve(profile_);
    schedule(now);
}

// manual is a sticky user latch; otherwise this is a curve asking for 100%,
// which must never clear the latch.
bool Fan::applyMax(bool enable, bool manual, uint64_t now) {
    if (!manual && maxManual_) return true;
    if (enable) {
        if (iface_ == Iface::VictusS) userDefineTrigger();
        uint32_t v = 1;
        if (!gamingQuery(GM_FAN_SPEED_MAX_SET, &v, sizeof(v))) return false;
        maxManual_ = manual;
        maxAuto_ = !manual;
        maxState_ = 1;
        maxKnown_ = true;
        lastSpdValid_ = false;
        nextKeepalive_ = now + KEEPALIVE_MS;
        return true;
    }
    maxAuto_ = false;
    if (manual) maxManual_ = false;
    nextKeepalive_ = 0;
    uint32_t v = 0;
    bool ok = gamingQuery(GM_FAN_SPEED_MAX_SET, &v, sizeof(v));
    if (ok) {
        maxState_ = 0;
        maxKnown_ = true;
    }
    if (curveEnabled_ && canOverride()) resetHysteresis();
    else if (iface_ == Iface::VictusS) releaseToEc();
    schedule(now);
    return ok;
}

std::optional<int> Fan::temperature(const std::string& zone) {
    auto valid = [](std::optional<int> t) { return t && *t > 0 && *t < 125 ? t : std::nullopt; };
    auto bios = [&]() -> std::optional<int> {
        uint8_t in[4] = {1, 0, 0, 0}, out[4] = {};
        if (!gamingQuery(GM_TEMPERATURE_GET, in, sizeof(in), out, sizeof(out))) return std::nullopt;
        return valid(int(out[0]));
    };
    if (zone == "bios") return bios();
    if (zone == "acpi") return valid(platform_.acpiTempC());
    if (zone == "gpu") return valid(platform_.gpuTempC());
    // Windows offers no CPU die sensor without a kernel driver, so "auto"
    // takes the hottest of what is there: it errs towards more cooling.
    std::optional<int> best;
    for (auto t : {bios(), valid(platform_.acpiTempC()), valid(platform_.gpuTempC())})
        if (t && (!best || *t > *best)) best = t;
    return best;
}

void Fan::curveWork(uint64_t now) {
    if (learning() || !workerNeeded()) return;
    nextCurve_ = now + CURVE_POLL_MS;

    auto cpuTemp = temperature(tempZone_);
    if (!cpuTemp) {
        if (!noTemp_) {
            logf("no temperature reading; fans left to the EC until one works");
            noTemp_ = true;
            if (maxAuto_) applyMax(false, false, now);
            releaseToEc();
        }
        return;
    }
    if (noTemp_) {
        noTemp_ = false;
        lastSpdValid_ = false;
    }
    int gpuTemp = *cpuTemp;
    if (!gpuTempZone_.empty())
        if (auto t = temperature(gpuTempZone_)) gpuTemp = *t;

    bool drive = curveEnabled_ && canOverride();
    bool ownGpu = drive && !gpuLinked();
    int cpuPct = drive ? withHysteresis(cpu_.points, cpu_.lastPct, *cpuTemp) : 0;
    int gpuPct = ownGpu ? withHysteresis(gpu_.points, gpu_.lastPct, gpuTemp) : cpuPct;

    // The max fan command spins both fans: use it only when both ask for 100.
    int demand = !curveEnabled_ ? 0 : (ownGpu ? std::min(cpuPct, gpuPct) : cpuPct);
    bool wantMax = drive && demand >= 100;
    if (wantMax != maxAuto_) applyMax(wantMax, false, now);

    if (!drive || maxState_) return;
    if (lastSpdValid_ && now > lastSpdAt_ + KEEPALIVE_MS) lastSpdValid_ = false;

    uint8_t cpuSpd = speedForPct(cpuPct, learnedCpu_, tblMin_, tblMax_);
    uint8_t gpuSpd;
    if (ownGpu) {
        gpuSpd = speedForPct(gpuPct, learnedFor(true), gpuTblMin_, gpuTblMax_);
    } else {
        // Same speed on both, plus the BIOS table's GPU offset.
        gpuSpd = cpuSpd == SPEED_AUTO ? SPEED_AUTO : uint8_t(std::clamp(cpuSpd + gpuDelta_, 0, 255));
    }
    if (lastSpdValid_ && cpuSpd == lastCpuSpd_ && gpuSpd == lastGpuSpd_) return;
    if (setSpeedPair(cpuSpd, gpuSpd)) {
        lastCpuSpd_ = cpuSpd;
        lastGpuSpd_ = gpuSpd;
        lastSpdValid_ = true;
        lastSpdAt_ = now;
    }
}

int Fan::rpm(int fan) {
    if (fan < 0 || fan > 1) return -1;
    uint8_t idx = uint8_t(fan);
    if (iface_ == Iface::VictusS) {
        uint8_t in = 0, buf[128] = {};
        if (!gamingQuery(GM_VICTUS_FAN_SPEED_GET, &in, 1, buf, sizeof(buf))) return -1;
        return buf[fan] * 100;
    }
    if (iface_ == Iface::Classic) {
        uint8_t buf[4] = {};
        if (!gamingQuery(GM_FAN_SPEED_GET, &idx, 1, buf, sizeof(buf))) return -1;
        return (buf[2] << 8) | buf[3];
    }
    return -1;
}

void Fan::startLearning(uint64_t now) {
    uint32_t on = 1;
    if (!gamingQuery(GM_FAN_SPEED_MAX_SET, &on, sizeof(on))) {
        logf("cannot run the fan RPM measurement; percent maps across the BIOS table");
        return;
    }
    learn_ = Learn::Boost;
    learnStepNo_ = bestCpu_ = bestGpu_ = quiet_ = 0;
    learnNext_ = now + 500;
}

// Fans take well over 10 s to reach full speed. Some boards only report the
// tach after the max command is cleared, hence the second phase.
void Fan::learnStep(uint64_t now) {
    int cpu = rpm(0), gpu = rpm(1);
    if (cpu > bestCpu_) {
        bestCpu_ = cpu;
        quiet_ = 0;
    } else if (bestCpu_ >= 2500) {
        quiet_++;
    }
    bestGpu_ = std::max(bestGpu_, gpu);
    learnStepNo_++;

    if (learn_ == Learn::Boost) {
        if (quiet_ < 4 && learnStepNo_ < 40) {
            learnNext_ = now + 500;
            return;
        }
        uint32_t off = 0;
        if (gamingQuery(GM_FAN_SPEED_MAX_SET, &off, sizeof(off))) {
            maxState_ = 0;
            maxKnown_ = true;
        }
        if (bestCpu_ < 1000) {
            learn_ = Learn::Release;
            learnStepNo_ = quiet_ = 0;
            learnNext_ = now + 250;
            return;
        }
    } else if (learnStepNo_ < 16 && !(bestCpu_ >= 2500 && quiet_ >= 4)) {
        learnNext_ = now + 250;
        return;
    }

    learn_ = Learn::Idle;
    releaseToEc();
    if (learnedValid(bestCpu_)) {
        learnedCpu_ = bestCpu_;
        learnedGpu_ = bestGpu_ <= 20000 ? bestGpu_ : 0;
        logf("learned max fan RPM: cpu %d gpu %d", learnedCpu_, learnedGpu_);
        store_.save("max_rpm", {{"cpu", std::to_string(learnedCpu_)}, {"gpu", std::to_string(learnedGpu_)}});
        resetHysteresis();
        schedule(now);
    } else if (learnTries_ < 3) {
        learnTries_++;
        retryAt_ = now + 30000;
    }
    if (!ready_) finishStartup(now);
}

void Fan::init(const FanConfig& cfg, uint64_t now) {
    cfg_ = cfg;
    detectIface();
    if (iface_ == Iface::VictusS && !loadFanTable())
        logf("BIOS fan table unavailable; custom curves disabled");

    if (iface_ == Iface::VictusS) {
        uint32_t off = 0;
        if (gamingQuery(GM_FAN_SPEED_MAX_SET, &off, sizeof(off))) {
            maxState_ = 0;
            maxKnown_ = true;
        }
        releaseToEc();
    }

    if (auto kv = store_.load("max_rpm")) {
        auto c = parseUint((*kv)["cpu"], 20000), g = parseUint((*kv)["gpu"], 20000);
        if (c && g && learnedValid(int(*c))) {
            learnedCpu_ = int(*c);
            learnedGpu_ = int(*g);
        }
    }
    if (iface_ != Iface::None && !learnedCpu_) startLearning(now);
    if (!learning()) finishStartup(now);
}

void Fan::finishStartup(uint64_t now) {
    auto kv = store_.load("fan_state");
    if (kv) {
        applySaved(*kv, now);
    } else {
        // Nothing saved: leave the EC's thermal mode alone, just show the
        // reference curve (or drive it when configured to).
        presetCurve(profile_);
        curveEnabled_ = cfg_.autoPresetCurves && canOverride();
        schedule(now);
    }
    ready_ = true;
    persist();
}

void Fan::applySaved(const KeyValues& saved, uint64_t now) {
    KeyValues kv = saved;
    std::string profile = isProfile(kv["profile"]) ? kv["profile"] : std::string();
    auto cpu = parseCurve(kv["curve"], 0);
    bool wantOverride = false;
    if (cpu && kv["curve_user_saved"] == "1") {
        cpu_.points = *cpu;
        cpu_.userSaved = true;
        wantOverride = kv["curve_enabled"] == "1";
    } else {
        presetCurve(profile.empty() ? profile_ : profile);
    }
    if (auto gpu = parseCurve(kv["gpu_curve"], 0)) {
        gpu_.points = *gpu;
        gpu_.userSaved = true;
    }
    // Restored without probing: a sensor may not answer yet this early in boot.
    auto sensor = [](const std::string& v) { return v == "bios" || v == "acpi" || v == "gpu" ? v : std::string(); };
    tempZone_ = sensor(kv["temp_zone"]);
    gpuTempZone_ = sensor(kv["gpu_temp_zone"]);
    curveEnabled_ = wantOverride && canOverride();
    if (!profile.empty()) setProfile(profile, now);
    if (kv["max_fan_manual"] == "1") applyMax(true, true, now);
    else schedule(now);
}

void Fan::persist() {
    if (!ready_) return;
    KeyValues kv{{"profile", profile_},
                 {"curve_user_saved", cpu_.userSaved ? "1" : "0"},
                 {"curve_enabled", curveEnabled_ ? "1" : "0"},
                 {"max_fan_manual", maxManual_ ? "1" : "0"},
                 {"curve", cpu_.userSaved ? formatCurve(cpu_.points) : ""},
                 {"gpu_curve", gpu_.userSaved ? formatCurve(gpu_.points) : ""},
                 {"temp_zone", tempZone_},
                 {"gpu_temp_zone", gpuTempZone_}};
    if (!store_.save("fan_state", kv)) logf("could not save fan state");
}

void Fan::tick(uint64_t now) {
    if (learning()) {
        if (now >= learnNext_) learnStep(now);
        return;
    }
    if (retryAt_ && now >= retryAt_ && !maxState_) {
        retryAt_ = 0;
        startLearning(now);
        return;
    }
    if (nextKeepalive_ && now >= nextKeepalive_ && maxState_) {
        // Sending "on" again while it is on does not restart the firmware's
        // timer; switching off and straight back on does.
        uint32_t off = 0, on = 1;
        gamingQuery(GM_FAN_SPEED_MAX_SET, &off, sizeof(off));
        if (iface_ == Iface::VictusS) userDefineTrigger();
        gamingQuery(GM_FAN_SPEED_MAX_SET, &on, sizeof(on));
        nextKeepalive_ = now + KEEPALIVE_MS;
    }
    if (nextCurve_ && now >= nextCurve_) {
        nextCurve_ = 0;
        curveWork(now);
    }
}

void Fan::resume(uint64_t now) {
    if (!ready_ || !available()) return;
    // The EC forgets fan state across sleep.
    resetHysteresis();
    writeProfileByte(profile_);
    gpuModesForProfile(profile_);
    if (maxState_) {
        uint32_t on = 1;
        gamingQuery(GM_FAN_SPEED_MAX_SET, &on, sizeof(on));
        nextKeepalive_ = now + KEEPALIVE_MS;
    }
    schedule(now);
}

void Fan::powerSourceChanged() {
    if (profile_ != "performance" || !plSupported_ || !plDefaultSupported()) return;
    userDefineTrigger();
    setCpuLimits(0, 0);
}

void Fan::shutdown() {
    persist();
    ready_ = false;
    learn_ = Learn::Idle;
    maxManual_ = maxAuto_ = curveEnabled_ = false;
    nextKeepalive_ = nextCurve_ = retryAt_ = 0;
    if (!available()) return;
    uint32_t off = 0;
    gamingQuery(GM_FAN_SPEED_MAX_SET, &off, sizeof(off));
    maxState_ = 0;
    releaseToEc();
}

std::string Fan::maxRpmText() const {
    if (!learnedValid(learnedCpu_)) return "unknown";
    return std::to_string(learnedCpu_) + " " + std::to_string(learnedGpu_);
}

int Fan::maxFan() {
    // Some ECs keep reporting 1 after max was cleared, so our own state wins.
    if (maxKnown_) return maxState_;
    uint32_t v = 0;
    return gamingQuery(GM_FAN_SPEED_MAX_GET, &v, sizeof(v), &v, sizeof(v)) && v ? 1 : 0;
}

std::string Fan::setMaxFan(bool on, uint64_t now) {
    if (learning()) return "busy measuring fan speeds, try again shortly";
    if (!applyMax(on, true, now)) return "firmware refused the max fan command";
    persist();
    return {};
}

std::string Fan::curveText() const { return cpu_.points.empty() ? "(unset)" : formatCurve(cpu_.points); }

std::string Fan::gpuCurveText() const { return gpuLinked() ? "(cpu)" : formatCurve(gpu_.points); }

int Fan::learnedFor(bool gpu) const {
    int v = gpu ? learnedGpu_ : learnedCpu_;
    return learnedValid(v) ? v : learnedCpu_;
}

std::string Fan::setCurve(const std::string& value, uint64_t now) {
    std::string v = trim(value);
    if (learning()) return "busy measuring fan speeds, try again shortly";
    if (v == "default" || v == "ec") {
        restoreEc(now);
        persist();
        return {};
    }
    if (!curveHwSupported()) return "custom fan curves are not supported on this machine";
    auto curve = parseCurve(v, learnedFor(false));
    if (!curve) return "invalid curve, expected 2-8 temp:percent points";
    cpu_ = {*curve, -1, true};
    curveEnabled_ = true;
    lastSpdValid_ = false;
    schedule(now);
    persist();
    return {};
}

std::string Fan::setGpuCurve(const std::string& value, uint64_t now) {
    std::string v = trim(value);
    if (learning()) return "busy measuring fan speeds, try again shortly";
    if (v == "cpu" || v == "default") {
        gpu_ = {};
        lastSpdValid_ = false;
        schedule(now);
        persist();
        return {};
    }
    if (!curveHwSupported()) return "custom fan curves are not supported on this machine";
    auto curve = parseCurve(v, learnedFor(true));
    if (!curve) return "invalid curve, expected 2-8 temp:percent points";
    gpu_ = {*curve, -1, true};
    lastSpdValid_ = false;
    schedule(now);
    persist();
    return {};
}

std::string Fan::setCurveEnabled(bool on, uint64_t now) {
    if (learning()) return "busy measuring fan speeds, try again shortly";
    if (!on) {
        restoreEc(now);
        persist();
        return {};
    }
    if (!curveHwSupported()) return "custom fan curves are not supported on this machine";
    if (!cpu_.userSaved || cpu_.points.size() < 2) return "save a fan curve first";
    curveEnabled_ = true;
    resetHysteresis();
    schedule(now);
    persist();
    return {};
}

std::string Fan::setTempZone(const std::string& value) {
    std::string v = trim(value);
    if (v == "auto" || v == "default" || v.empty()) v.clear();
    else if (v != "bios" && v != "acpi" && v != "gpu") return "sensor must be auto, bios, acpi or gpu";
    else if (!temperature(v)) return "that sensor gives no reading";
    tempZone_ = v;
    persist();
    return {};
}

std::string Fan::setGpuTempZone(const std::string& value) {
    std::string v = trim(value);
    if (v == "cpu" || v == "default" || v.empty()) v.clear();
    else if (v != "bios" && v != "acpi" && v != "gpu") return "sensor must be cpu, bios, acpi or gpu";
    else if (!temperature(v)) return "that sensor gives no reading";
    gpuTempZone_ = v;
    gpu_.lastPct = -1;
    lastSpdValid_ = false;
    persist();
    return {};
}

std::string Fan::powerLimitsText() const {
    if (!plSupported_) return "unsupported";
    if (!plKnown_ || (pl1_ == 0 && pl2_ == 0)) return "default";
    return std::to_string(pl1_) + " " + std::to_string(pl2_);
}

std::string Fan::setPowerLimits(const std::string& value) {
    if (!plSupported_) return "power limits are not supported on this machine";
    auto pl = parsePowerLimits(value);
    if (!pl) return "expected 'default' or '<pl1> <pl2>' in watts";
    userDefineTrigger();
    switch (setCpuLimits(pl->first, pl->second)) {
    case 0: return {};
    case 1: return "resetting to default is not supported on this board";
    default: return "firmware refused the power limits";
    }
}

} // namespace omen
