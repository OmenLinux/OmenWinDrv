// SPDX-License-Identifier: GPL-3.0-only
#include "pipe.h"

#include <sddl.h>

#include "parse.h"

namespace omen {
namespace {

constexpr size_t MAX_LINE = 4096;
constexpr int MAX_CLIENTS = 16, MAX_SUBSCRIBERS = 8;
constexpr DWORD IO_TIMEOUT_MS = 3000;
// Enabling or disabling a GPU takes a while.
constexpr DWORD REPLY_TIMEOUT_MS = 30000;

// One overlapped operation, abandoned on timeout or when `stop` is signalled.
bool transfer(HANDLE pipe, HANDLE stop, bool isRead, void* buf, DWORD len, DWORD& done,
              DWORD timeout = IO_TIMEOUT_MS) {
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;
    BOOL ok = isRead ? ReadFile(pipe, buf, len, nullptr, &ov) : WriteFile(pipe, buf, len, nullptr, &ov);
    if (ok || GetLastError() == ERROR_IO_PENDING) {
        HANDLE waits[2] = {ov.hEvent, stop};
        if (WaitForMultipleObjects(stop ? 2 : 1, waits, FALSE, timeout) != WAIT_OBJECT_0) CancelIo(pipe);
        ok = GetOverlappedResult(pipe, &ov, &done, TRUE);
    } else {
        ok = FALSE;
    }
    CloseHandle(ov.hEvent);
    return ok != FALSE;
}

bool readLine(HANDLE pipe, HANDLE stop, std::string& line, DWORD timeout = IO_TIMEOUT_MS) {
    line.clear();
    char buf[512];
    while (line.size() <= MAX_LINE) {
        DWORD n = 0;
        if (!transfer(pipe, stop, true, buf, sizeof(buf), n, timeout) || n == 0) return false;
        line.append(buf, n);
        size_t nl = line.find('\n');
        if (nl != std::string::npos) {
            line.resize(nl);
            return true;
        }
    }
    return false;
}

bool writeLine(HANDLE pipe, HANDLE stop, std::string line) {
    line += '\n';
    DWORD n = 0;
    return transfer(pipe, stop, false, line.data(), DWORD(line.size()), n) && n == line.size();
}

} // namespace

PipeServer::PipeServer(std::wstring name, Handler handler)
    : name_(std::move(name)), handler_(std::move(handler)), stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

HANDLE PipeServer::createInstance(bool first) {
    // No network logons; interactive users may connect, as the `input` group
    // may use the sysfs files on Linux.
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(D;;GA;;;NU)(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)", SDDL_REVISION_1, &sd, nullptr))
        return INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    HANDLE pipe = CreateNamedPipeW(
        name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, 4096,
        4096, 0, &sa);
    LocalFree(sd);
    return pipe;
}

bool PipeServer::start() {
    HANDLE pipe = createInstance(true);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    acceptor_ = std::thread([this, pipe] { acceptLoop(pipe); });
    return true;
}

void PipeServer::stop() {
    if (stopping_.exchange(true)) return;
    SetEvent(stop_);
    changed_.notify_all();
    if (acceptor_.joinable()) acceptor_.join();
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return clients_ == 0; });
    CloseHandle(stop_);
}

void PipeServer::acceptLoop(HANDLE pipe) {
    while (!stopping_) {
        if (pipe == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(stop_, 500) != WAIT_TIMEOUT) break;
            pipe = createInstance(false);
            continue;
        }
        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool connected = false;
        if (ConnectNamedPipe(pipe, &ov) || GetLastError() == ERROR_PIPE_CONNECTED) {
            connected = true;
        } else if (GetLastError() == ERROR_IO_PENDING) {
            HANDLE waits[2] = {ov.hEvent, stop_};
            if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) CancelIo(pipe);
            DWORD n = 0;
            connected = GetOverlappedResult(pipe, &ov, &n, TRUE) != FALSE;
        }
        CloseHandle(ov.hEvent);

        HANDLE client = pipe;
        pipe = stopping_ ? INVALID_HANDLE_VALUE : createInstance(false);
        {
            std::lock_guard lock(mutex_);
            if (connected && !stopping_ && clients_ < MAX_CLIENTS) {
                clients_++;
                std::thread([this, client] { serve(client); }).detach();
                continue;
            }
        }
        CloseHandle(client);
    }
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
}

void PipeServer::serve(HANDLE pipe) {
    std::string request;
    if (readLine(pipe, stop_, request)) {
        request = trim(request);
        if (request == "subscribe") serveSubscriber(pipe);
        else if (writeLine(pipe, stop_, handler_(request))) FlushFileBuffers(pipe);
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    std::lock_guard lock(mutex_);
    clients_--;
    changed_.notify_all();
}

void PipeServer::serveSubscriber(HANDLE pipe) {
    uint64_t seen;
    {
        std::lock_guard lock(mutex_);
        if (subscribers_ >= MAX_SUBSCRIBERS) return;
        subscribers_++;
        seen = sequence_;
    }
    bool alive = writeLine(pipe, stop_, "ok");
    while (alive && !stopping_) {
        std::deque<std::string> pending;
        {
            std::unique_lock lock(mutex_);
            changed_.wait_for(lock, std::chrono::seconds(2), [&] { return stopping_ || sequence_ > seen; });
            for (const auto& [seq, line] : events_)
                if (seq > seen) pending.push_back(line);
            seen = sequence_;
        }
        for (const auto& line : pending) alive = alive && writeLine(pipe, stop_, line);
        DWORD available = 0;
        alive = alive && PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr);
    }
    std::lock_guard lock(mutex_);
    subscribers_--;
}

void PipeServer::broadcast(const std::string& line) {
    std::lock_guard lock(mutex_);
    events_.emplace_back(++sequence_, line);
    if (events_.size() > 16) events_.pop_front();
    changed_.notify_all();
}

bool pipeRequest(const std::wstring& name, const std::string& request, std::string& reply) {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 3 && pipe == INVALID_HANDLE_VALUE; attempt++) {
        // SECURITY_IDENTIFICATION: whoever serves the pipe cannot act as us.
        pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe == INVALID_HANDLE_VALUE && (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeW(name.c_str(), 2000)))
            return false;
    }
    if (pipe == INVALID_HANDLE_VALUE) return false;
    bool ok = writeLine(pipe, nullptr, request) && readLine(pipe, nullptr, reply, REPLY_TIMEOUT_MS);
    CloseHandle(pipe);
    return ok;
}

} // namespace omen
