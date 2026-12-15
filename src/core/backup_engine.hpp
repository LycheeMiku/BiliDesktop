#pragma once

#include "core/backup_store.hpp"
#include "core/bili_api.hpp"
#include "core/download_queue.hpp"
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace bili {

struct BackupRemovalResult {
    int deletedRules = 0;
    int deletedFiles = 0;
    std::string error;
};

class BackupEngine {
public:
    BackupEngine(BackupStore& store, BiliApi& api, DownloadQueue& queue);
    ~BackupEngine();

    static std::filesystem::path FolderDirectory(const std::filesystem::path& root, const std::string& title, int64_t folderId);
    static std::filesystem::path FolderDirectory(const BackupRule& rule);

    void StartScheduler();
    void StopScheduler();
    void TriggerCheckNow();
    void RunDueOnce(const std::atomic<bool>* cancel = nullptr);

    BackupRemovalResult RemoveRules(const std::vector<BackupRule>& rules, bool deleteFiles);

    void SetOnChanged(std::function<void()> cb);

private:
    struct VerifyKey {
        uintmax_t length = 0;
        int64_t writeTime = 0;
        double duration = -1.0;
        int64_t session = 0;
        bool operator==(const VerifyKey&) const = default;
    };

    void RunRule(const BackupRule& rule, const std::atomic<bool>* cancel);
    bool IsComplete(const std::filesystem::path& path, std::optional<double> duration, const std::atomic<bool>* cancel, const std::function<MediaStreams()>& getStreams);
    void NotifyChanged();

    BackupStore& store_;
    BiliApi& api_;
    DownloadQueue& queue_;
    std::mutex runMutex_;
    std::mutex cacheMutex_;
    std::map<std::string, VerifyKey> verifiedCache_;
    std::mutex cbMutex_;
    std::function<void()> onChanged_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> wake_{false};
    std::thread scheduler_;
};

} // namespace bili
