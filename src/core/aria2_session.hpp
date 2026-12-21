#pragma once

#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace bili {

struct TransferProgress {
    std::string stage;
    int64_t completed = 0;
    int64_t total = 0;
    int64_t bytesPerSecond = 0;
    int connections = 0;
};

class TransferControl {
public:
    std::function<void(const std::string&, const std::string&)> onIdentity;
    std::function<void(const TransferProgress&)> onProgress;

    bool IsCanceled() const { return canceled_.load(); }
    bool IsPaused() const { return paused_.load(); }
    bool IsSkipped() const { return skipped_.load(); }
    bool CanPause() const { return canPause_.load(); }
    const std::atomic<bool>& CancelFlag() const { return canceled_; }

    void MarkSkipped() { skipped_.store(true); }
    void PrepareTransfer() { canPause_.store(true); }
    void BeginProcessing() { canPause_.store(false); }

    bool Pause() {
        if (!canPause_.load() || canceled_.load()) return false;
        paused_.store(true);
        return true;
    }
    void Resume() {
        paused_.store(false);
        cv_.notify_all();
    }
    void Cancel() {
        canceled_.store(true);
        paused_.store(false);
        cv_.notify_all();
    }

    void SetPausedWait(std::function<void()> hook) {
        std::lock_guard lock(mu_);
        pausedWaitHook_ = std::move(hook);
    }

    void WaitIfPaused() {
        if (canceled_.load()) throw std::runtime_error("已取消");
        if (!paused_.load()) return;
        std::function<void()> hook;
        {
            std::lock_guard lock(mu_);
            hook = pausedWaitHook_;
        }
        if (hook) {
            hook();
        } else {
            WaitResumeOrCancel();
        }
        if (canceled_.load()) throw std::runtime_error("已取消");
    }

    void WaitResumeOrCancel() {
        std::unique_lock lock(mu_);
        cv_.wait(lock, [&] { return !paused_.load() || canceled_.load(); });
        if (canceled_.load()) throw std::runtime_error("已取消");
    }

private:
    std::atomic<bool> canceled_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> skipped_{false};
    std::atomic<bool> canPause_{true};
    std::mutex mu_;
    std::condition_variable cv_;
    std::function<void()> pausedWaitHook_;
};

class AriaSession {
public:
    ~AriaSession();
    AriaSession(const AriaSession&) = delete;
    AriaSession& operator=(const AriaSession&) = delete;

    static std::unique_ptr<AriaSession> Start(int cacheMiB = 16, const std::atomic<bool>* cancel = nullptr, std::optional<bool> forceDisableIpv6 = std::nullopt);
    static std::vector<std::string> OrderMediaUrls(const std::vector<std::string>& urls);
    static bool IsPcdnUrl(const std::string& url);
    static bool HasGlobalIpv6Route();
    static bool IsIpv6UnreachableError(const std::string& message);
    static void ForceIpv4ForSession();

    bool Ipv6Disabled() const { return ipv6Disabled_; }

    void Download(
        const std::vector<std::string>& urls,
        const std::filesystem::path& directory,
        const std::string& name,
        const std::function<void(const std::string&)>& progress,
        const std::string& label,
        const std::string& userAgent,
        int connections = 8,
        TransferControl* control = nullptr);

private:
    AriaSession(HANDLE process, HANDLE job, int port, std::string secret, std::filesystem::path configPath, bool ipv6Disabled);
    std::string CallJsonRpc(const std::string& method, const std::string& paramsJsonArray, const std::atomic<bool>* cancel = nullptr, int maxRetries = 3);
    void DownloadAttempt(
        const std::vector<std::string>& urls,
        const std::filesystem::path& directory,
        const std::string& name,
        const std::function<void(const std::string&)>& progress,
        const std::string& label,
        const std::string& userAgent,
        int connections,
        TransferControl* control,
        bool sendRangeZeroHeader = false);

    HANDLE process_ = nullptr;
    HANDLE job_ = nullptr;
    int port_ = 0;
    std::string secret_;
    std::filesystem::path configPath_;
    bool ipv6Disabled_ = false;
};

} // namespace bili
