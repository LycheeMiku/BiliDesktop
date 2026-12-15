#pragma once

#include "core/backup_store.hpp"
#include "core/bili_api.hpp"
#include "core/download_queue.hpp"
#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace bili {

class KeywordPolicy {
public:
    static bool Matches(const SearchVideo& item, const KeywordRule& rule);
    static std::filesystem::path Folder(const KeywordRule& rule);
    static std::string BaseName(const VideoInfo& video, const VideoPage& part, int index, const VideoStream& stream);
};

class KeywordEngine {
public:
    KeywordEngine(BackupStore& store, BiliApi& api, DownloadQueue& queue);
    ~KeywordEngine();

    void StartScheduler();
    void StopScheduler();
    void TriggerCheckNow();
    void RunDueOnce(const std::atomic<bool>* cancel = nullptr);
    void SetOnChanged(std::function<void()> cb);

private:
    void RunRule(const KeywordRule& rule, const std::atomic<bool>* cancel);
    void NotifyChanged();

    BackupStore& store_;
    BiliApi& api_;
    DownloadQueue& queue_;
    std::mutex runMutex_;
    std::mutex cbMutex_;
    std::function<void()> onChanged_;
    int64_t lastSearchMs_ = 0;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> wake_{false};
    std::thread scheduler_;
};

} // namespace bili
