// SPDX-License-Identifier: GPL-3.0-only
// Fan curves, thermal profiles and power limits (omen_fan.c).
#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "hal.h"
#include "parse.h"

namespace omen {

struct FanConfig {
    int speed0Auto = -1;          // -1 detect from board, 0 no, 1 yes
    bool autoPresetCurves = false; // drive the built-in curve on profile switch
};

class Fan {
public:
    enum class Iface { None, Classic, VictusS };

    Fan(IBios& bios, IPlatform& platform, IStore& store) : bios_(bios), platform_(platform), store_(store) {}

    void init(const FanConfig& cfg, uint64_t now);
    void tick(uint64_t now);
    void resume(uint64_t now);
    void powerSourceChanged();
    void shutdown(); // hands the fans back to the EC

    bool available() const { return iface_ != Iface::None; }
    Iface iface() const { return iface_; }
    bool learning() const { return learn_ != Learn::Idle; }

    int rpm(int fan); // -1 if unreadable
    std::string maxRpmText() const;
    int maxFan();
    std::string setMaxFan(bool on, uint64_t now); // "" on success, else the error
    const std::string& profile() const { return profile_; }
    std::string setProfile(const std::string& name, uint64_t now);
    std::string curveText() const;
    std::string gpuCurveText() const;
    std::string setCurve(const std::string& value, uint64_t now);
    std::string setGpuCurve(const std::string& value, uint64_t now);
    bool curveEnabled() const { return curveEnabled_; }
    std::string setCurveEnabled(bool on, uint64_t now);
    std::string tempZone() const { return tempZone_.empty() ? "(auto)" : tempZone_; }
    std::string setTempZone(const std::string& value);
    std::string gpuTempZone() const { return gpuTempZone_.empty() ? "(cpu)" : gpuTempZone_; }
    std::string setGpuTempZone(const std::string& value);
    std::string powerLimitsText() const;
    std::string setPowerLimits(const std::string& value);
    std::optional<int> temperature(const std::string& zone); // "", "auto", "bios", "acpi", "gpu"

private:
    struct FanCurve {
        Curve points;
        int lastPct = -1;
        bool userSaved = false;
    };
    enum class Learn { Idle, Boost, Release };

    bool gamingQuery(uint32_t type, const void* in, size_t insize, void* out = nullptr, size_t outsize = 0);
    void detectIface();
    bool loadFanTable();
    bool speed0IsAuto() const;
    bool useOmenV1() const;
    bool plDefaultSupported() const;
    int userDefineTrigger();
    int writeProfileByte(const std::string& name);
    void gpuModesForProfile(const std::string& name);
    int setCpuLimits(int pl1, int pl2);
    void presetCurve(const std::string& name);
    bool curveHwSupported() const { return iface_ == Iface::VictusS && tableValid_; }
    bool canOverride() const { return curveHwSupported() && cpu_.points.size() >= 2; }
    bool gpuLinked() const { return !gpu_.userSaved || gpu_.points.size() < 2; }
    bool workerNeeded() const;
    void schedule(uint64_t now);
    void resetHysteresis();
    void afterProfile(const std::string& name, uint64_t now);
    uint8_t speedForPct(int pct, int learned, uint8_t tmin, uint8_t tmax) const;
    bool setSpeedPair(uint8_t cpu, uint8_t gpu);
    bool releaseToEc();
    void restoreEc(uint64_t now);
    bool applyMax(bool enable, bool manual, uint64_t now);
    void curveWork(uint64_t now);
    void learnStep(uint64_t now);
    void startLearning(uint64_t now);
    void finishStartup(uint64_t now);
    int learnedFor(bool gpu) const;
    void applySaved(const KeyValues& kv, uint64_t now);
    void persist();

    IBios& bios_;
    IPlatform& platform_;
    IStore& store_;
    FanConfig cfg_;
    Iface iface_ = Iface::None;

    uint8_t tblMin_ = 0, tblMax_ = 0, gpuTblMin_ = 0, gpuTblMax_ = 0;
    int gpuDelta_ = 0;
    bool tableValid_ = false;

    FanCurve cpu_, gpu_;
    bool curveEnabled_ = false;
    std::string tempZone_, gpuTempZone_;
    std::string profile_ = "normal";

    int maxState_ = 0;
    bool maxKnown_ = false, maxManual_ = false, maxAuto_ = false;
    uint64_t nextKeepalive_ = 0, nextCurve_ = 0; // 0 = not scheduled

    uint8_t lastCpuSpd_ = 0, lastGpuSpd_ = 0;
    bool lastSpdValid_ = false;
    uint64_t lastSpdAt_ = 0;
    bool noTemp_ = false;

    int learnedCpu_ = 0, learnedGpu_ = 0;
    Learn learn_ = Learn::Idle;
    int learnStepNo_ = 0, bestCpu_ = 0, bestGpu_ = 0, quiet_ = 0, learnTries_ = 0;
    uint64_t learnNext_ = 0, retryAt_ = 0;

    int pl1_ = 0, pl2_ = 0;
    bool plKnown_ = false, plSupported_ = true, gpuModesSupported_ = true;
    bool ready_ = false; // saved state has been applied; changes may be persisted
};

} // namespace omen
