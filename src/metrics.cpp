// SPDX-License-Identifier: GPL-3.0-only
#include "metrics.h"

#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <iphlpapi.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace omen {
namespace {

constexpr size_t TOP_PROCESSES = 8;
constexpr ULONGLONG MIN_INTERVAL_MS = 500;

class Counter {
public:
    Counter(PDH_HQUERY query, const wchar_t* path) {
        if (PdhAddEnglishCounterW(query, path, 0, &handle_) != ERROR_SUCCESS) handle_ = nullptr;
    }

    template <class Visit>
    void each(Visit visit) const {
        if (!handle_) return;
        const DWORD format = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
        DWORD size = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(handle_, format, &size, &count, nullptr) != PDH_MORE_DATA) return;
        std::vector<unsigned char> buffer(size);
        auto items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        if (PdhGetFormattedCounterArrayW(handle_, format, &size, &count, items) != ERROR_SUCCESS) return;
        for (DWORD i = 0; i < count; i++) {
            DWORD s = items[i].FmtValue.CStatus;
            if (s == PDH_CSTATUS_VALID_DATA || s == PDH_CSTATUS_NEW_DATA)
                visit(std::wstring(items[i].szName), items[i].FmtValue.doubleValue);
        }
    }

private:
    PDH_HCOUNTER handle_ = nullptr;
};

struct Process {
    std::wstring name;
    double cpu = 0, gpu = 0, ramMb = 0;
};

std::string jsonString(const std::wstring& s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), utf8.data(), n, nullptr, nullptr);
    std::string out = "\"";
    for (unsigned char c : utf8) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += char(c);
        } else if (c < 0x20) {
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", c);
            out += esc;
        } else {
            out += char(c);
        }
    }
    return out + "\"";
}

std::string number(double v) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%.1f", v);
    return buf;
}

// Bytes through physical adapters only, so VPN traffic is not counted twice.
void networkTotals(ULONG64& down, ULONG64& up) {
    down = up = 0;
    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR) return;
    for (ULONG i = 0; i < table->NumEntries; i++) {
        const MIB_IF_ROW2& row = table->Table[i];
        if (!row.InterfaceAndOperStatusFlags.HardwareInterface || row.InterfaceAndOperStatusFlags.FilterInterface)
            continue;
        down += row.InOctets;
        up += row.OutOctets;
    }
    FreeMibTable(table);
}

} // namespace

int runMetrics() {
    PDH_HQUERY query = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS) return 1;
    // "Process V2" instances are named "name:pid".
    Counter cpu(query, L"\\Process V2(*)\\% Processor Time");
    Counter memory(query, L"\\Process V2(*)\\Working Set - Private");
    Counter gpu(query, L"\\GPU Engine(*)\\Utilization Percentage");
    Counter totalCpu(query, L"\\Processor Information(*)\\% Processor Time");
    ULONG64 lastDown = 0, lastUp = 0;
    ULONGLONG lastTime = GetTickCount64();
    networkTotals(lastDown, lastUp);
    PdhCollectQueryData(query); // rates need two samples
    Sleep(500);

    double cores = double(std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)));
    char line[64];
    ULONGLONG collected = 0;
    while (fgets(line, sizeof(line), stdin)) {
        // Rates over a few milliseconds are noise (100% CPU, every process
        // idle), so requests that arrive close together are spaced out.
        ULONGLONG age = GetTickCount64() - collected;
        if (age < MIN_INTERVAL_MS) Sleep(DWORD(MIN_INTERVAL_MS - age));
        collected = GetTickCount64();
        PdhCollectQueryData(query);
        std::map<unsigned long, Process> processes;
        auto split = [](const std::wstring& instance, std::wstring& name) -> unsigned long {
            size_t colon = instance.rfind(L':');
            if (colon == std::wstring::npos) return 0;
            name = instance.substr(0, colon);
            return wcstoul(instance.c_str() + colon + 1, nullptr, 10);
        };
        cpu.each([&](const std::wstring& instance, double v) {
            std::wstring name;
            if (unsigned long pid = split(instance, name)) { // skips Idle and _Total
                processes[pid].name = name;
                processes[pid].cpu = v / cores;
            }
        });
        memory.each([&](const std::wstring& instance, double v) {
            std::wstring name;
            auto it = processes.find(split(instance, name));
            if (it != processes.end()) it->second.ramMb = v / (1024.0 * 1024.0);
        });
        // One instance per process and engine: "pid_12_..._engtype_3D". As in
        // Task Manager, a process's figure is its busiest engine type.
        std::map<std::pair<unsigned long, std::wstring>, double> engines;
        gpu.each([&](const std::wstring& instance, double v) {
            size_t type = instance.find(L"engtype_");
            if (instance.rfind(L"pid_", 0) == 0 && type != std::wstring::npos)
                engines[{wcstoul(instance.c_str() + 4, nullptr, 10), instance.substr(type)}] += v;
        });
        for (const auto& [key, v] : engines) {
            auto it = processes.find(key.first);
            if (it != processes.end()) it->second.gpu = std::max(it->second.gpu, std::min(v, 100.0));
        }

        double total = 0, down = 0, up = 0;
        totalCpu.each([&](const std::wstring& instance, double v) {
            if (instance == L"_Total") total = std::min(v, 100.0);
        });
        ULONG64 received = 0, sent = 0;
        networkTotals(received, sent);
        ULONGLONG time = GetTickCount64();
        if (time > lastTime) {
            double seconds = double(time - lastTime) / 1000.0;
            if (received >= lastDown) down = double(received - lastDown) / seconds;
            if (sent >= lastUp) up = double(sent - lastUp) / seconds;
        }
        lastDown = received;
        lastUp = sent;
        lastTime = time;

        std::vector<std::pair<unsigned long, Process>> top(processes.begin(), processes.end());
        size_t n = std::min(TOP_PROCESSES, top.size());
        std::partial_sort(top.begin(), top.begin() + n, top.end(), [](const auto& a, const auto& b) {
            if (a.second.cpu != b.second.cpu) return a.second.cpu > b.second.cpu;
            return a.second.ramMb > b.second.ramMb;
        });

        std::string out = "{\"cpu\":" + number(total) + ",\"netDown\":" + number(down) + ",\"netUp\":" + number(up) +
                          ",\"processes\":[";
        for (size_t i = 0; i < n; i++) {
            const auto& [pid, p] = top[i];
            out += std::string(i ? "," : "") + "{\"pid\":" + std::to_string(pid) + ",\"name\":" + jsonString(p.name) +
                   ",\"cpu\":" + number(p.cpu) + ",\"gpu\":" + number(p.gpu) + ",\"ramMb\":" + number(p.ramMb) + "}";
        }
        out += "]}\n";
        fputs(out.c_str(), stdout);
        fflush(stdout);
    }
    PdhCloseQuery(query);
    return 0;
}

} // namespace omen
