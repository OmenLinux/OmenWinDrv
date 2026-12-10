// SPDX-License-Identifier: GPL-3.0-only
#include <cstdarg>
#include <cstdio>

#include "driver.h"
#include "sim.h"

namespace omen {
void logf(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
}
} // namespace omen

using namespace omen;

static int failures = 0, checks = 0;
#define CHECK(x)                                                    \
    do {                                                            \
        checks++;                                                   \
        if (!(x)) {                                                 \
            failures++;                                             \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x);     \
        }                                                           \
    } while (0)

// A driver on simulated hardware with a manual clock.
struct Rig {
    SimBios bios;
    SimPlatform platform;
    MemStore store;
    uint64_t now = 1000;
    Driver driver{bios, platform, store};

    Rig() = default;
    void start() { driver.init(now); }
    void run(uint64_t ms, uint64_t step = 50) {
        for (uint64_t end = now + ms; now < end;) {
            now += step;
            driver.tick(now);
        }
    }
    std::string get(const char* name) { return driver.read(name).text; }
    bool set(const char* name, const std::string& v) { return driver.write(name, v, now).ok; }
    int count(uint32_t command, uint32_t type) const {
        int n = 0;
        for (const auto& c : bios.calls) n += c.command == command && c.type == type;
        return n;
    }
};

static void testParsers() {
    CHECK(parseColor("FF8000") && *parseColor("FF8000") == (Color{255, 128, 0}));
    CHECK(parseColor("#0000ff\n") && parseColor("#0000ff\n")->b == 255);
    CHECK(!parseColor("1000000"));
    CHECK(!parseColor("red"));
    CHECK(!parseColor(""));

    auto g = parseGradient("0,1:FF0000,00FF00;2,3:0000FF\n");
    CHECK(g && g->size() == 2 && (*g)[0].zoneMask == 3 && (*g)[1].zoneMask == 12);
    CHECK(g && formatGradient(*g) == "0,1:FF0000,00FF00;2,3:0000FF");
    CHECK(!parseGradient("4:FF0000"));
    CHECK(!parseGradient("0:"));
    CHECK(!parseGradient("FF0000"));
    CHECK(!parseGradient("0:1,2,3,4,5,6,7,8,9,a,b,c,d,e,f,10,11"));
    CHECK(!parseGradient(std::string(600, 'a')));

    CHECK(formatCurve(*parseCurve("60:50 40:0 90:max", 0)) == "40:0 60:50 90:100");
    CHECK(formatCurve(*parseCurve("40:2900 80:100", 5800)) == "40:50 80:100");
    CHECK(!parseCurve("40:2900 80:100", 0));
    CHECK(!parseCurve("40:10", 0));
    CHECK(!parseCurve("121:10 40:5", 0));
    CHECK(!parseCurve("1:1 2:2 3:3 4:4 5:5 6:6 7:7 8:8 9:9", 0));
    CHECK(!parseCurve("40:-1 50:2", 0));

    CHECK(parsePowerLimits("default") && parsePowerLimits("0 0")->first == 0);
    CHECK(parsePowerLimits("45 90\n")->second == 90);
    CHECK(!parsePowerLimits("90 45"));
    CHECK(!parsePowerLimits("45"));
    CHECK(!parsePowerLimits("45 255"));
}

static void testAnimations() {
    Zones base;
    base.fill({200, 100, 50});
    for (int m = 0; m < int(Anim::Count); m++) {
        CHECK(animFromName(animName(Anim(m))) == Anim(m));
        for (int speed = 1; speed <= 10; speed++)
            for (uint64_t t = 0; t < 45000; t += 497) animFrame(Anim(m), speed, t, base, {});
    }
    CHECK(animFrame(Anim::Breathing, 1, 0, base, {})[0] == (Color{100, 50, 25}));
    CHECK(animFrame(Anim::Disco, 1, 200, base, {})[0] == (Color{0, 0, 0}));
    CHECK(animFrame(Anim::Spectrum, 1, 0, base, {})[3] == (Color{255, 0, 0}));
    auto g = *parseGradient("0:000000,FF0000");
    CHECK(animFrame(Anim::Gradient, 1, 1500, base, g)[0] == (Color{127, 0, 0}));
    CHECK(animFrame(Anim::Gradient, 1, 1500, base, g)[1] == base[1]);
}

static void testLighting() {
    Rig r;
    r.start();
    CHECK(r.set("all", "FF0000"));
    CHECK(r.bios.table[25] == 255 && r.bios.table[34] == 255);
    CHECK(r.set("zone02", "00FF00"));
    CHECK(r.bios.table[31] == 0 && r.bios.table[32] == 255 && r.bios.table[25] == 255);
    CHECK(r.get("zone02") == "#00ff00");
    CHECK(r.set("brightness", "50"));
    CHECK(r.bios.table[25] == 127);
    CHECK(r.set("brightness", "500") && r.get("brightness") == "100");
    CHECK(!r.set("zone04", "FF0000"));
    CHECK(!r.set("all", "nope"));
    CHECK(!r.set("animation_speed", "0"));
    CHECK(!r.set("animation_mode", "staticx"));

    // An animation costs at most one table write per frame and no reads.
    r.bios.record = true;
    CHECK(r.set("animation_mode", "rainbow"));
    r.bios.calls.clear();
    r.run(1000);
    CHECK(r.count(CMD_FOURZONE, 3) > 5 && r.count(CMD_FOURZONE, 3) <= 20);
    CHECK(r.count(CMD_FOURZONE, 2) == 0);
    r.bios.record = false;
    CHECK(r.set("all", "0000FF") && r.get("animation_mode") == "static");

    r.set("brightness_lock", "1");
    CHECK(r.set("brightness", "0") && r.get("brightness") == "0");
    CHECK(r.set("brightness_lock", "1") && r.get("brightness") == "100");
    CHECK(r.store.files["config"]["brightness_lock"] == "1");
}

static void testResumeAndPersistence() {
    Rig r;
    r.start();
    r.set("all", "FF00FF");
    r.set("brightness", "80");
    r.set("animation_speed", "7");
    r.set("gradient_config", "0:FF0000,00FF00");
    r.run(100);

    // The EC drops colours and the lighting bit across sleep.
    r.driver.suspend();
    std::memset(r.bios.table, 0, sizeof(r.bios.table));
    r.bios.lighting = 100;
    r.driver.resume(r.now);
    CHECK(r.bios.table[25] == 204 && r.bios.lighting == 228);

    // Same without any notification: a long gap between ticks.
    std::memset(r.bios.table, 0, sizeof(r.bios.table));
    r.bios.lighting = 100;
    r.now += 60000;
    r.driver.tick(r.now);
    CHECK(r.bios.table[25] == 204 && r.bios.lighting == 228);

    // Fn-F4 off stays off across sleep.
    r.bios.lighting = 100;
    r.driver.suspend();
    r.driver.resume(r.now);
    CHECK(r.bios.lighting == 100);
    r.driver.shutdown();

    SimBios fresh;
    Driver again(fresh, r.platform, r.store);
    again.init(1);
    CHECK(again.read("brightness").text == "80");
    CHECK(again.read("animation_speed").text == "7");
    CHECK(again.read("gradient_config").text == "0:FF0000,00FF00");
    CHECK(fresh.table[25] == 204);
}

// A rig past the first run RPM measurement.
static void ready(Rig& r) {
    r.start();
    r.run(30000);
}

static void testRpmLearning() {
    Rig r;
    r.start();
    CHECK(r.get("fan/max_rpm") == "unknown");
    CHECK(!r.set("fan/max_fan", "1")); // busy
    CHECK(!r.set("fan/thermal_profile", "performance"));
    CHECK(r.bios.maxFan == 1);
    r.run(30000);
    CHECK(r.get("fan/max_rpm") == "5800 6100");
    CHECK(r.bios.maxFan == 0);
    CHECK(r.store.files["max_rpm"]["cpu"] == "5800");
}

static void testFanCurve() {
    Rig r;
    ready(r);
    // Out of the box the EC keeps the fans.
    CHECK(r.get("fan/fan_curve_enable") == "0");
    CHECK(r.get("fan/fan_curve") == "45:0 55:28 68:55 82:78 98:95");
    CHECK(!r.set("fan/fan_curve_enable", "1")); // nothing saved yet

    r.bios.temperature = 60;
    CHECK(r.set("fan/fan_curve", "40:0 60:50 80:100"));
    r.run(2000);
    CHECK(r.bios.speed[0] == 29 && r.bios.speed[1] == 31); // 50% of 5800, gpu +2

    // Hysteresis: 2 degrees down holds, a big drop follows.
    r.bios.temperature = 58;
    r.run(2000);
    CHECK(r.bios.speed[0] == 29);
    r.bios.temperature = 50;
    r.platform.acpi = 40;
    r.run(2000);
    CHECK(r.bios.speed[0] < 29);

    // The hottest sensor wins in auto mode.
    r.platform.gpu = 70;
    r.run(2000);
    CHECK(r.bios.speed[0] > 29);

    // 100% on both fans uses the max fan command, and releases it again.
    r.bios.temperature = 85;
    r.run(2000);
    CHECK(r.bios.maxFan == 1 && r.get("fan/max_fan") == "1");
    r.bios.temperature = 50;
    r.platform.gpu = 40;
    r.run(3000);
    CHECK(r.bios.maxFan == 0);

    // No temperature at all: hand the fans back.
    r.bios.temperature = 0;
    r.platform.acpi.reset();
    r.platform.gpu.reset();
    r.run(2000);
    CHECK(r.bios.speed[0] == 0 && r.bios.speed[1] == 0);

    CHECK(r.set("fan/fan_curve", "default") && r.get("fan/fan_curve_enable") == "0");
    CHECK(!r.set("fan/fan_curve", "40:10"));
}

static void testKeepaliveAndGpuCurve() {
    Rig r;
    ready(r);
    r.bios.temperature = 60;
    r.set("fan/fan_curve", "40:0 60:50 80:100");
    CHECK(r.set("fan/gpu_fan_curve", "40:0 60:40 80:100"));
    r.run(2000);
    CHECK(r.bios.speed[0] == 29 && r.bios.speed[1] == 24);

    r.bios.record = true;
    r.bios.calls.clear();
    r.run(200000, 500);
    CHECK(r.count(CMD_GAMING, 0x2E) >= 20 && r.count(CMD_GAMING, 0x2E) <= 25); // about every 8 s

    CHECK(r.set("fan/max_fan", "1"));
    r.bios.calls.clear();
    r.run(200000, 500);
    CHECK(r.count(CMD_GAMING, 0x27) >= 44 && r.count(CMD_GAMING, 0x27) <= 50); // off and on
    CHECK(r.set("fan/max_fan", "0") && r.bios.maxFan == 0);
    CHECK(r.set("fan/gpu_fan_curve", "cpu") && r.get("fan/gpu_fan_curve") == "(cpu)");
}

static void testSpeedZeroBoard() {
    Rig r;
    r.platform.board = "8E35";
    ready(r);
    r.bios.temperature = 30;
    r.platform.acpi = 30;
    r.platform.gpu = 30;
    r.bios.record = true;
    r.set("fan/fan_curve", "40:0 60:50");
    r.run(3000);
    r.set("fan/fan_curve", "default");
    r.driver.shutdown();
    // This EC stops the fans on speed 0, so it must never be sent.
    for (const auto& c : r.bios.calls)
        if (c.command == CMD_GAMING && c.type == 0x2E) CHECK(c.in[0] != 0 && c.in[1] != 0);
}

static void testProfilesAndPower() {
    Rig r;
    ready(r);
    CHECK(r.set("fan/thermal_profile", "performance"));
    CHECK(r.bios.profileByte == 0x31 && r.bios.gpuModes[0] == 1 && r.bios.gpuModes[3] == 87);
    CHECK(r.set("fan/thermal_profile", "silent"));
    CHECK(r.bios.profileByte == 0x30 && r.bios.gpuModes[1] == 1);
    CHECK(!r.set("fan/thermal_profile", "turbo"));

    CHECK(r.set("fan/power_limits", "45 90") && r.get("fan/power_limits") == "45 90");
    CHECK(r.bios.powerLimits[0] == 45 && r.bios.powerLimits[2] == 0xFF);
    CHECK(r.set("fan/power_limits", "default"));

    // Windows power mode drives the profile, on change only.
    r.platform.mode = PowerMode::Performance;
    r.run(3000);
    CHECK(r.get("fan/thermal_profile") == "performance");
    r.set("fan/thermal_profile", "normal");
    r.run(3000);
    CHECK(r.get("fan/thermal_profile") == "normal");

    Rig other;
    other.platform.board = "8C58"; // must never receive 0/0
    ready(other);
    other.bios.record = true;
    other.set("fan/thermal_profile", "performance");
    other.driver.powerSourceChanged();
    CHECK(other.count(CMD_GAMING, 0x29) == 0);
    CHECK(!other.set("fan/power_limits", "default"));
}

static void testFanRestore() {
    Rig r;
    ready(r);
    r.set("fan/thermal_profile", "performance");
    r.set("fan/fan_curve", "30:30 90:80");
    CHECK(r.set("fan/gpu_fan_temp_zone", "gpu"));
    r.driver.shutdown();
    CHECK(r.bios.speed[0] == 0 && r.bios.maxFan == 0);

    SimBios fresh;
    r.platform.gpu.reset(); // not answering yet at boot
    Driver again(fresh, r.platform, r.store);
    again.init(1);
    CHECK(again.read("fan/gpu_fan_temp_zone").text == "gpu");
    CHECK(again.read("fan/thermal_profile").text == "performance");
    CHECK(again.read("fan/fan_curve").text == "30:30 90:80");
    CHECK(again.read("fan/fan_curve_enable").text == "1");
}

static void testHotkeysAndClassic() {
    Rig r;
    r.start();
    CHECK(r.driver.hotkey(0x1d, 0x21a5) == std::optional<std::string>("omen"));
    CHECK(r.driver.hotkey(0x1d, 0) == std::optional<std::string>("omen")); // firmware query
    CHECK(r.driver.hotkey(0x4, 0x121a4) == std::optional<std::string>("winlock"));
    CHECK(!r.driver.hotkey(0x7, 0x21a5));

    Rig c;
    c.bios.victus = false;
    c.start();
    c.run(30000);
    CHECK(c.get("fan/cpu_fan_rpm") == "3000");
    CHECK(!c.set("fan/fan_curve", "40:0 60:50"));
    CHECK(c.set("fan/max_fan", "1") && c.bios.maxFan == 1);
    CHECK(!c.driver.read("mute_led").ok);
}

static void testGpu() {
    Rig r;
    r.start();
    CHECK(r.get("gpu/status") == "supported=1 mode=hybrid next=hybrid modes=integrated,hybrid,nvidia");

    CHECK(r.set("gpu/mode", "integrated") && !r.platform.nvidiaOn);
    CHECK(r.get("gpu/status").find("mode=integrated next=integrated") != std::string::npos);

    // Performance re-enables the GPU first and applies after a restart.
    auto reply = r.driver.write("gpu/mode", "nvidia", r.now);
    CHECK(reply.ok && reply.text == "restart" && r.platform.nvidiaOn && r.bios.mux == 1);
    CHECK(r.get("gpu/status").find("mode=hybrid next=nvidia") != std::string::npos);

    // Battery cancels a pending discrete switch before disabling anything.
    CHECK(r.set("gpu/mode", "integrated") && r.bios.mux == 0 && !r.platform.nvidiaOn);
    CHECK(r.set("gpu/mode", "hybrid") && r.platform.nvidiaOn);
    CHECK(!r.set("gpu/mode", "turbo"));

    // A service restart within the same boot still knows what is pending.
    r.set("gpu/mode", "nvidia");
    Driver again(r.bios, r.platform, r.store);
    again.init(r.now);
    CHECK(again.read("gpu/status").text.find("mode=hybrid next=nvidia") != std::string::npos);

    // After the reboot the panel runs on NVIDIA: it must never be disabled.
    r.platform.boot += 5000;
    r.platform.hasIntegrated = false;
    Driver booted(r.bios, r.platform, r.store);
    booted.init(r.now);
    CHECK(booted.read("gpu/status").text == "supported=1 mode=nvidia next=nvidia modes=hybrid,nvidia");
    CHECK(!booted.write("gpu/mode", "integrated", r.now).ok && r.platform.nvidiaOn);
    reply = booted.write("gpu/mode", "hybrid", r.now);
    CHECK(reply.ok && reply.text == "restart" && r.bios.mux == 0);
    CHECK(!booted.write("gpu/mode", "integrated", r.now).ok && r.platform.nvidiaOn);

    // Discrete mode set in BIOS setup while disabled: switch the GPU back on.
    Rig bios;
    bios.bios.mux = 1;
    bios.platform.nvidiaOn = false;
    bios.start();
    CHECK(bios.platform.nvidiaOn);

    Rig noIgpu;
    noIgpu.platform.hasIntegrated = false;
    noIgpu.start();
    CHECK(!noIgpu.set("gpu/mode", "integrated") && noIgpu.platform.nvidiaOn);

    Rig noMux;
    noMux.bios.muxSupported = false;
    noMux.start();
    CHECK(noMux.get("gpu/status").find("modes=integrated,hybrid") != std::string::npos);
    CHECK(!noMux.set("gpu/mode", "nvidia") && noMux.set("gpu/mode", "integrated"));

    Rig refused;
    refused.platform.refuseGpuChange = true;
    refused.start();
    CHECK(!refused.set("gpu/mode", "integrated"));

    Rig none;
    none.platform.hasNvidia = false;
    none.start();
    CHECK(none.get("gpu/status").rfind("supported=0", 0) == 0 && !none.set("gpu/mode", "hybrid"));
}

// Max fan has to be re-sent well inside the ~20 s some firmware allows.
static void testMaxFanRefresh() {
    Rig r;
    r.store.files["max_rpm"] = {{"cpu", "5800"}, {"gpu", "6100"}};
    r.start();
    CHECK(r.set("fan/max_fan", "1"));
    for (int period = 0; period < 5; period++) {
        r.bios.record = true;
        r.bios.calls.clear();
        for (int i = 0; i < 150; i++) r.driver.tick(r.now += 100);
        CHECK(r.count(CMD_GAMING, 0x27) >= 2); // switched off, then on again
        CHECK(r.bios.maxFan == 1);
    }
    CHECK(r.set("fan/max_fan", "0"));
    for (int i = 0; i < 300; i++) r.driver.tick(r.now += 100);
    CHECK(r.bios.maxFan == 0);
}

int main() {
    testMaxFanRefresh();
    testGpu();
    testParsers();
    testAnimations();
    testLighting();
    testResumeAndPersistence();
    testRpmLearning();
    testFanCurve();
    testKeepaliveAndGpuCurve();
    testSpeedZeroBoard();
    testProfilesAndPower();
    testFanRestore();
    testHotkeysAndClassic();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
