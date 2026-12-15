#pragma once

#include <windows.h>
#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace bili {

class SingleInstance {
public:
    explicit SingleInstance(const std::string& identityOverride = "");
    ~SingleInstance();

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool IsPrimary() const { return isPrimary_; }
    void StartListening(std::function<void()> onActivate);
    bool NotifyPrimary(int timeoutMs = 3000);
    void Stop();

private:
    HANDLE mutex_ = nullptr;
    HANDLE stopEvent_ = nullptr;
    std::wstring pipePath_;
    bool isPrimary_ = false;
    std::atomic<bool> stopping_{false};
    std::thread listener_;
};

} // namespace bili
