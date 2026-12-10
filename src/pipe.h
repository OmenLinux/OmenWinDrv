// SPDX-License-Identifier: GPL-3.0-only
// Local control channel, standing in for sysfs. One request line per
// connection:
//   get <name> | set <name> <value> | status | subscribe
// Replies are "ok [value]" or "err <message>". A subscriber instead receives
// "key omen" / "key winlock" lines for as long as it stays connected.
#pragma once
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace omen {

constexpr const wchar_t* PIPE_NAME = L"\\\\.\\pipe\\omen-rgb-keyboard";

class PipeServer {
public:
    using Handler = std::function<std::string(const std::string& request)>;

    PipeServer(std::wstring name, Handler handler);
    ~PipeServer() { stop(); }

    bool start(); // false if the name is already taken
    void stop();
    void broadcast(const std::string& line);

private:
    HANDLE createInstance(bool first);
    void acceptLoop(HANDLE pipe);
    void serve(HANDLE pipe);
    void serveSubscriber(HANDLE pipe);

    std::wstring name_;
    Handler handler_;
    HANDLE stop_;
    std::thread acceptor_;

    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::pair<uint64_t, std::string>> events_;
    uint64_t sequence_ = 0;
    int clients_ = 0, subscribers_ = 0;
    std::atomic<bool> stopping_{false};
};

// Client side. Returns false if the service cannot be reached.
bool pipeRequest(const std::wstring& name, const std::string& request, std::string& reply);

} // namespace omen
