// SPDX-License-Identifier: GPL-3.0-only
// Sensors, machine identity and state files.
#include <windows.h>
#include <aclapi.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <setupapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <sddl.h>
#include <shlobj.h>

#include <algorithm>
#include <vector>

#include "parse.h"
#include "windows_hal.h"

namespace omen {
namespace {

std::string biosString(const char* value) {
    char buf[256] = {};
    DWORD size = sizeof(buf) - 1;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", value, RRF_RT_REG_SZ, nullptr, buf,
                     &size) != ERROR_SUCCESS)
        return {};
    return trim(buf);
}

// Calls `visit` for every present PCI display adapter.
template <class Visit>
void forEachPciDisplay(Visit visit) {
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, L"PCI", nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return;
    SP_DEVINFO_DATA info{sizeof(info)};
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &info); i++) {
        wchar_t id[MAX_DEVICE_ID_LEN] = {};
        if (CM_Get_Device_IDW(info.DevInst, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) continue;
        ULONG status = 0, problem = 0;
        if (CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0) != CR_SUCCESS) continue;
        bool nvidia = wcsstr(id, L"VEN_10DE") != nullptr;
        bool disabled = (status & DN_HAS_PROBLEM) && problem == CM_PROB_DISABLED;
        // The other GPU only counts as usable when it is actually running.
        visit(info.DevInst, DisplayAdapter{nvidia, nvidia ? !disabled : (status & DN_STARTED) != 0});
    }
    SetupDiDestroyDeviceInfoList(set);
}

class WindowsPlatform : public IPlatform {
public:
    WindowsPlatform() {
        board_ = biosString("BaseBoardProduct");
        product_ = biosString("SystemProductName");

        if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) query_ = nullptr;
        if (query_ && PdhAddEnglishCounterW(query_, L"\\Thermal Zone Information(*)\\Temperature", 0, &thermal_) !=
                          ERROR_SUCCESS)
            thermal_ = nullptr;

        powrprof_ = LoadLibraryExW(L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (powrprof_)
            overlay_ = reinterpret_cast<GetOverlay>(GetProcAddress(powrprof_, "PowerGetEffectiveOverlayScheme"));
    }

    ~WindowsPlatform() override {
        if (query_) PdhCloseQuery(query_);
        stopNvml();
        if (powrprof_) FreeLibrary(powrprof_);
    }

    std::string boardName() override { return board_; }
    std::string productName() override { return product_; }

    std::optional<int> acpiTempC() override {
        if (!thermal_ || PdhCollectQueryData(query_) != ERROR_SUCCESS) return std::nullopt;
        DWORD size = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(thermal_, PDH_FMT_LONG, &size, &count, nullptr) != PDH_MORE_DATA)
            return std::nullopt;
        std::vector<uint8_t> buf(size);
        auto items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
        if (PdhGetFormattedCounterArrayW(thermal_, PDH_FMT_LONG, &size, &count, items) != ERROR_SUCCESS)
            return std::nullopt;
        std::optional<int> best;
        for (DWORD i = 0; i < count; i++) {
            int c = items[i].FmtValue.longValue - 273; // reported in kelvin
            if (c > 0 && c < 125 && (!best || c > *best)) best = c;
        }
        return best;
    }

    std::optional<int> gpuTempC() override {
        void* device = nullptr;
        unsigned temp = 0;
        if (!startNvml() || getHandle_(0, &device) != 0 || getTemp_(device, 0, &temp) != 0) return std::nullopt;
        return int(temp);
    }

    std::optional<PowerMode> powerMode() override {
        static const GUID EFFICIENCY = {0x961cc777, 0x2547, 0x4f9d, {0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a}};
        static const GUID PERFORMANCE = {0xded574b5, 0x45a0, 0x4f42, {0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38}};
        GUID scheme{};
        if (!overlay_ || overlay_(&scheme) != 0) return std::nullopt;
        if (IsEqualGUID(scheme, EFFICIENCY)) return PowerMode::Efficiency;
        if (IsEqualGUID(scheme, PERFORMANCE)) return PowerMode::Performance;
        return PowerMode::Balanced;
    }

    std::vector<DisplayAdapter> displayAdapters() override {
        std::vector<DisplayAdapter> out;
        forEachPciDisplay([&](DEVINST, DisplayAdapter a) { out.push_back(a); });
        return out;
    }

    bool setNvidiaEnabled(bool enabled) override {
        bool found = false, ok = true;
        stopNvml(); // an open handle on the GPU would veto disabling it
        nextNvmlTry_ = 0;
        forEachPciDisplay([&](DEVINST device, DisplayAdapter a) {
            if (!a.nvidia) return;
            found = true;
            if (enabled) {
                ok = CM_Enable_DevNode(device, 0) == CR_SUCCESS && ok;
            } else if (CM_Disable_DevNode(device, CM_DISABLE_PERSIST | CM_DISABLE_UI_NOT_OK) != CR_SUCCESS) {
                // A vetoed request must not take effect at the next boot.
                CM_Enable_DevNode(device, 0);
                ok = false;
            }
        });
        return found && ok;
    }

    uint64_t bootTimeSeconds() override {
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        uint64_t ticks = (uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime; // 100 ns since 1601
        return ticks / 10000000 - 11644473600ull - GetTickCount64() / 1000;
    }

private:
    // Part of the NVIDIA display driver; absent on other machines. Loaded on
    // demand and only while the GPU is enabled.
    bool startNvml() {
        if (nvml_) return true;
        if (GetTickCount64() < nextNvmlTry_) return false;
        nextNvmlTry_ = GetTickCount64() + 30000;
        bool enabled = false;
        forEachPciDisplay([&](DEVINST, DisplayAdapter a) { enabled = enabled || (a.nvidia && a.enabled); });
        if (!enabled) return false;
        nvml_ = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!nvml_) return false;
        auto init = reinterpret_cast<int (*)()>(GetProcAddress(nvml_, "nvmlInit_v2"));
        getHandle_ = reinterpret_cast<GetHandle>(GetProcAddress(nvml_, "nvmlDeviceGetHandleByIndex_v2"));
        getTemp_ = reinterpret_cast<GetTemp>(GetProcAddress(nvml_, "nvmlDeviceGetTemperature"));
        if (init && getHandle_ && getTemp_ && init() == 0) return true;
        FreeLibrary(nvml_);
        nvml_ = nullptr;
        return false;
    }

    void stopNvml() {
        if (!nvml_) return;
        if (auto shutdown = reinterpret_cast<int (*)()>(GetProcAddress(nvml_, "nvmlShutdown"))) shutdown();
        FreeLibrary(nvml_);
        nvml_ = nullptr;
    }

    using GetHandle = int (*)(unsigned, void**);
    using GetTemp = int (*)(void*, int, unsigned*);
    using GetOverlay = DWORD(WINAPI*)(GUID*);

    std::string board_, product_;
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER thermal_ = nullptr;
    HMODULE nvml_ = nullptr, powrprof_ = nullptr;
    GetHandle getHandle_ = nullptr;
    GetTemp getTemp_ = nullptr;
    GetOverlay overlay_ = nullptr;
    ULONGLONG nextNvmlTry_ = 0;
};

// SYSTEM and administrators: full. Users: read. Nothing inherited from above,
// where ordinary users may create files.
bool protectDirectory(const std::wstring& dir) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FR;;;BU)", SDDL_REVISION_1, &sd, nullptr))
        return false;
    PSID owner = nullptr;
    PACL dacl = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    GetSecurityDescriptorOwner(sd, &owner, &defaulted);
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    std::wstring path = dir;
    DWORD err = SetNamedSecurityInfoW(
        path.data(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, owner, nullptr,
        dacl, nullptr);
    LocalFree(sd);
    return err == ERROR_SUCCESS;
}

class FileStore : public IStore {
public:
    FileStore(std::wstring dir, bool usable) : dir_(std::move(dir)), usable_(usable) {}

    std::optional<KeyValues> load(const std::string& name) override {
        if (!usable_) return std::nullopt;
        HANDLE f = CreateFileW(path(name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return std::nullopt;
        char buf[8192];
        DWORD n = 0;
        BOOL ok = ReadFile(f, buf, sizeof(buf), &n, nullptr);
        CloseHandle(f);
        if (!ok) return std::nullopt;
        KeyValues kv;
        for (const auto& line : split(std::string_view(buf, n), '\n')) {
            std::string t = trim(line);
            size_t eq = t.find('=');
            if (t.empty() || t[0] == '#' || eq == std::string::npos) continue;
            kv[trim(t.substr(0, eq))] = trim(t.substr(eq + 1));
        }
        return kv;
    }

    bool save(const std::string& name, const KeyValues& values) override {
        if (!usable_) return false;
        std::string text;
        for (const auto& [k, v] : values) text += k + "=" + v + "\r\n";
        // Write aside and rename, so a power cut cannot leave half a file.
        std::wstring target = path(name), temp = target + L".tmp";
        DeleteFileW(temp.c_str());
        HANDLE f = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        DWORD n = 0;
        bool ok = WriteFile(f, text.data(), DWORD(text.size()), &n, nullptr) && n == text.size();
        CloseHandle(f);
        return ok && MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
    }

private:
    std::wstring path(const std::string& name) const {
        return dir_ + L"\\" + std::wstring(name.begin(), name.end()) + L".ini";
    }
    std::wstring dir_;
    bool usable_;
};

} // namespace

std::unique_ptr<IPlatform> openWindowsPlatform() { return std::make_unique<WindowsPlatform>(); }

std::unique_ptr<IStore> openFileStore(const std::wstring& dir, bool protect) {
    CreateDirectoryW(dir.c_str(), nullptr);
    DWORD attrs = GetFileAttributesW(dir.c_str());
    bool usable = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
                  !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
    if (usable && protect) usable = protectDirectory(dir);
    if (!usable) logf("state directory unusable; settings will not persist");
    return std::make_unique<FileStore>(dir, usable);
}

std::wstring defaultStateDir() {
    PWSTR base = nullptr;
    std::wstring dir = L"C:\\ProgramData";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &base))) dir = base;
    CoTaskMemFree(base);
    return dir + L"\\OmenRgbKeyboard";
}

} // namespace omen
