// SPDX-License-Identifier: GPL-3.0-only
// omenrgb.exe: the Windows service and its command line client.
#include <windows.h>

#include <cstdarg>
#include <cstdio>

#include "driver.h"
#include "metrics.h"
#include "pipe.h"
#include "sim.h"
#include "windows_hal.h"

namespace omen {

static std::mutex g_logMutex;
static std::wstring g_logPath; // empty: stderr only

void logf(const char* fmt, ...) {
    char msg[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    std::lock_guard lock(g_logMutex);
    fprintf(stderr, "omenrgb: %s\n", msg);
    if (g_logPath.empty()) return;
    WIN32_FILE_ATTRIBUTE_DATA info{};
    bool tooBig = GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &info) && info.nFileSizeLow > 262144;
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath.c_str(), tooBig ? L"w" : L"a") || !f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d %s\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, msg);
    fclose(f);
}

namespace {

struct Options {
    bool simulate = false;
    std::wstring pipe = PIPE_NAME;
    std::wstring stateDir;
};

std::string handleRequest(Driver& driver, const std::string& request) {
    size_t space = request.find(' ');
    std::string verb = request.substr(0, space);
    std::string rest = space == std::string::npos ? "" : request.substr(space + 1);
    Reply reply{false, "unknown request"};
    if (verb == "status") {
        reply = {true, driver.status()};
    } else if (verb == "get") {
        reply = driver.read(rest);
    } else if (verb == "set") {
        size_t sep = rest.find(' ');
        if (sep == std::string::npos) reply = {false, "set needs a name and a value"};
        else reply = driver.write(rest.substr(0, sep), rest.substr(sep + 1), GetTickCount64());
    }
    std::string head = reply.ok ? "ok" : "err";
    return reply.text.empty() ? head : head + " " + reply.text;
}

// Runs the driver until `stop` is signalled. Shared by service and console.
class Host {
public:
    int run(const Options& opt, HANDLE stop, const std::function<void()>& onReady) {
        std::unique_ptr<IBios> bios;
        std::unique_ptr<IPlatform> platform;
        if (opt.simulate) {
            bios = std::make_unique<SimBios>();
            platform = std::make_unique<SimPlatform>();
        } else {
            bios = openWmiBios();
            if (!bios) {
                logf("HP WMI BIOS interface not found (not an HP OMEN, or not running as administrator)");
                return 2;
            }
            platform = openWindowsPlatform();
        }
        std::wstring dir = opt.stateDir.empty() ? defaultStateDir() : opt.stateDir;
        auto store = openFileStore(dir, !opt.simulate && opt.stateDir.empty());
        if (!opt.simulate) g_logPath = dir + L"\\driver.log";

        Driver driver(*bios, *platform, *store);
        PipeServer server(opt.pipe, [&](const std::string& r) { return handleRequest(driver, r); });
        // Claim the pipe before touching hardware, so a second copy stops here.
        if (!server.start()) {
            logf("cannot create the control pipe (error %lu); is another copy running?", GetLastError());
            return 3;
        }
        driver.init(GetTickCount64());
        {
            std::lock_guard lock(mutex_);
            driver_ = &driver;
        }
        std::thread events;
        if (!opt.simulate)
            events = std::thread([&] {
                watchWmiEvents(stop, [&](uint32_t id, uint32_t data) {
                    if (auto key = driver.hotkey(id, data)) server.broadcast("key " + *key);
                });
            });
        logf("%s started%s", DRIVER_VERSION, opt.simulate ? " (simulated hardware)" : "");
        onReady();

        while (WaitForSingleObject(stop, 15) == WAIT_TIMEOUT) driver.tick(GetTickCount64());

        server.stop();
        if (events.joinable()) events.join();
        {
            std::lock_guard lock(mutex_);
            driver_ = nullptr;
        }
        driver.shutdown();
        logf("stopped");
        return 0;
    }

    void powerEvent(DWORD type) {
        std::lock_guard lock(mutex_);
        if (!driver_) return;
        if (type == PBT_APMSUSPEND) driver_->suspend();
        else if (type == PBT_APMRESUMEAUTOMATIC) driver_->resume(GetTickCount64());
        else if (type == PBT_APMPOWERSTATUSCHANGE) driver_->powerSourceChanged();
    }

private:
    std::mutex mutex_;
    Driver* driver_ = nullptr;
};

Host g_host;
HANDLE g_stop = nullptr;
SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_status{SERVICE_WIN32_OWN_PROCESS};

void report(DWORD state, DWORD exitCode = 0) {
    g_status.dwCurrentState = state;
    g_status.dwControlsAccepted =
        state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_POWEREVENT : 0;
    g_status.dwWin32ExitCode = exitCode ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    g_status.dwServiceSpecificExitCode = exitCode;
    g_status.dwWaitHint = state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING ? 15000 : 0;
    SetServiceStatus(g_statusHandle, &g_status);
}

DWORD WINAPI serviceControl(DWORD control, DWORD eventType, void*, void*) {
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        report(SERVICE_STOP_PENDING);
        SetEvent(g_stop);
        return NO_ERROR;
    case SERVICE_CONTROL_POWEREVENT:
        g_host.powerEvent(eventType);
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

void WINAPI serviceMain(DWORD, wchar_t**) {
    g_statusHandle = RegisterServiceCtrlHandlerExW(L"OmenRgbKeyboard", serviceControl, nullptr);
    if (!g_statusHandle) return;
    report(SERVICE_START_PENDING);
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    int code = g_host.run(Options{}, g_stop, [] { report(SERVICE_RUNNING); });
    report(SERVICE_STOPPED, DWORD(code));
}

BOOL WINAPI consoleControl(DWORD) {
    SetEvent(g_stop);
    return TRUE;
}

std::string narrow(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

int usage() {
    printf("omenrgb %s - HP OMEN keyboard lighting and fan control\n\n"
           "  omenrgb status\n"
           "  omenrgb get <name>             e.g. brightness, fan/cpu_fan_rpm\n"
           "  omenrgb set <name> <value...>  e.g. set all FF0000, set fan/max_fan 1\n"
           "  omenrgb set gpu/mode <mode>    integrated, hybrid or nvidia\n"
           "  omenrgb metrics                process and network figures as JSON\n"
           "  omenrgb run [--simulate]       run in this console instead of as a service\n"
           "                [--state-dir <dir>]\n"
           "  --pipe <short-name>            use another control pipe (with any command)\n",
           DRIVER_VERSION);
    return 1;
}

} // namespace
} // namespace omen

int wmain(int argc, wchar_t** argv) {
    using namespace omen;
    Options opt;
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--simulate") opt.simulate = true;
        else if (a == L"--pipe" && i + 1 < argc) opt.pipe = std::wstring(L"\\\\.\\pipe\\") + argv[++i];
        else if (a == L"--state-dir" && i + 1 < argc) opt.stateDir = argv[++i];
        else args.push_back(a);
    }
    if (args.empty()) return usage();

    if (args[0] == L"service") {
        wchar_t name[] = L"OmenRgbKeyboard";
        SERVICE_TABLE_ENTRYW table[] = {{name, serviceMain}, {nullptr, nullptr}};
        return StartServiceCtrlDispatcherW(table) ? 0 : 1;
    }
    if (args[0] == L"metrics") return runMetrics();
    if (args[0] == L"run") {
        // A simulation must not overwrite the real settings.
        if (opt.simulate && opt.stateDir.empty()) {
            wchar_t temp[MAX_PATH];
            GetTempPathW(MAX_PATH, temp);
            opt.stateDir = std::wstring(temp) + L"OmenRgbKeyboard-sim";
        }
        g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        SetConsoleCtrlHandler(consoleControl, TRUE);
        return g_host.run(opt, g_stop, [] {});
    }

    std::string request;
    if (args[0] == L"status" && args.size() == 1) {
        request = "status";
    } else if (args[0] == L"get" && args.size() == 2) {
        request = "get " + narrow(args[1]);
    } else if (args[0] == L"set" && args.size() >= 3) {
        request = "set " + narrow(args[1]);
        for (size_t i = 2; i < args.size(); i++) request += " " + narrow(args[i]);
    } else {
        return usage();
    }
    std::string reply;
    if (!pipeRequest(opt.pipe, request, reply)) {
        fprintf(stderr, "cannot reach the OmenRgbKeyboard service\n");
        return 2;
    }
    bool ok = reply == "ok" || reply.rfind("ok ", 0) == 0;
    std::string text = reply.size() > (ok ? 3u : 4u) ? reply.substr(ok ? 3 : 4) : "";
    if (!text.empty()) fprintf(ok ? stdout : stderr, "%s\n", text.c_str());
    return ok ? 0 : 1;
}
