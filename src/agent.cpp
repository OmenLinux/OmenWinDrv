// SPDX-License-Identifier: GPL-3.0-only
// omen-key-agent.exe: runs in the user's session (a service cannot send input
// there) and turns the Omen key into something Windows can bind.
//
// Omen key -> F24, Windows key lock event -> F23, unless
// HKCU\Software\OmenRgbKeyboard has an "OmenKeyCommand" string, which is then
// started on an Omen key press.
#include <windows.h>
#include <shellapi.h>

#include <string>

#include "pipe.h"

namespace {

void tapKey(WORD vk) {
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = vk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

// True for a "Run as administrator" process of a user who also has a normal one.
bool elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return true;
    TOKEN_ELEVATION_TYPE type{};
    DWORD size = 0;
    bool known = GetTokenInformation(token, TokenElevationType, &type, sizeof(type), &size) != FALSE;
    CloseHandle(token);
    return !known || type == TokenElevationTypeFull;
}

void onOmenKey() {
    wchar_t command[1024] = {};
    DWORD size = sizeof(command) - sizeof(wchar_t);
    // The command lives where any of the user's programs can change it, so it
    // is ignored when this process has more rights than they do.
    if (elevated() ||
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\OmenRgbKeyboard", L"OmenKeyCommand", RRF_RT_REG_SZ, nullptr,
                     command, &size) != ERROR_SUCCESS ||
        !command[0]) {
        tapKey(VK_F24);
        return;
    }
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

void listen() {
    HANDLE pipe = CreateFileW(omen::PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return;
    DWORD n = 0;
    if (WriteFile(pipe, "subscribe\n", 10, &n, nullptr)) {
        std::string buffer;
        char chunk[256];
        while (ReadFile(pipe, chunk, sizeof(chunk), &n, nullptr) && n) {
            buffer.append(chunk, n);
            size_t nl;
            while ((nl = buffer.find('\n')) != std::string::npos) {
                std::string line = buffer.substr(0, nl);
                buffer.erase(0, nl + 1);
                if (line == "key omen") onOmenKey();
                else if (line == "key winlock") tapKey(VK_F23);
            }
            if (buffer.size() > 4096) break;
        }
    }
    CloseHandle(pipe);
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    CreateMutexW(nullptr, TRUE, L"Local\\OmenKeyAgent");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    for (;;) {
        listen();
        Sleep(3000);
    }
}
