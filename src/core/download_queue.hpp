#pragma once

#include "core/aria2_session.hpp"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace bili {

enum class DownloadState { Waiting, Running, Paused, Canceling, Failed, Canceled, Completed, Skipped };

struct AutomaticDownloadKey {
    bool isKeyword = false;
    int64_t ruleId = 0;
    std::string bvid;
    int64_t cid = 0;
    std::string directory;

    auto operator<=>(const AutomaticDownloadKey&) const = default;
};

struct DownloadEntrySnapshot {
    int64_t id = 0;
    std::string title;
    std::string destination;
    DownloadState state = DownloadState::Waiting;
    std::string stateText;
    double percent = 0.0;
    std::string progressText = "—";
    std::string speedText = "—";
    std::string connectionsText = "—";
    std::string etaText = "—";
    bool canPause = false;
    bool canRetry = false;
    bool isActive = false;
    std::optional<int64_t> backupRuleId;
};

class DownloadQueue;

class DownloadEntry : public std::enable_shared_from_this<DownloadEntry> {
public:
    using WorkFn = std::function<std::string(TransferControl&, const std::function<void(const std::string&)>&)>;

    DownloadEntry(DownloadQueue& queue, int64_t id, std::string title, std::string destination, WorkFn work, std::optional<int64_t> backupRuleId = std::nullopt);
    ~DownloadEntry();

    int64_t Id() const { return id_; }
    std::optional<int64_t> BackupRuleId() const { return backupRuleId_; }
    DownloadEntrySnapshot Snapshot() const;
    bool IsActive() const;
    bool CanRetry() const;
    DownloadState State() const;
    std::string Destination() const;

    void Start();
    void Restart(std::string title, std::string destination, WorkFn newWork);
    void Pause();
    void Resume();
    void Cancel();
    void Retry();
    void Retire();
    void MarkCompleted();
    void WaitCompletion();
    bool TryGetCompletedRecord(std::string& titleOut, std::string& destinationOut) const;

private:
    friend class DownloadQueue;
    enum class BeginStatus { Run, Skip, CanceledEarly, PausedWhileWaiting };

    bool StartNoNotify();
    bool PauseNoNotify();
    bool ResumeNoNotify();
    bool CancelNoNotify();
    BeginStatus BeginExecution(int generation);
    void RunOnWorker(int generation, std::shared_ptr<TransferControl> current, WorkFn workCopy);
    void NotifyChanged();

    DownloadQueue& queue_;
    int64_t id_ = 0;
    std::optional<int64_t> backupRuleId_;
    mutable std::mutex mu_;
    std::condition_variable doneCv_;
    std::string title_;
    std::string destination_;
    WorkFn work_;
    DownloadState state_ = DownloadState::Waiting;
    std::string detail_ = "等待下载任务…";
    std::optional<TransferProgress> transfer_;
    std::shared_ptr<TransferControl> control_;
    int attempt_ = 0;
    bool retired_ = false;
    bool pausedWhileWaiting_ = false;
    bool queued_ = false;
    bool executing_ = false;
};

struct BatchRemoveResult {
    int removed = 0;
    int skippedActive = 0;
};

class DownloadQueue {
public:
    static DownloadQueue& Shared();
    explicit DownloadQueue(std::optional<std::filesystem::path> historyPath = std::nullopt);
    ~DownloadQueue();

    std::shared_ptr<DownloadEntry> Enqueue(std::string title, std::string path, DownloadEntry::WorkFn work, std::optional<int64_t> backupRuleId = std::nullopt);
    std::shared_ptr<DownloadEntry> EnqueueAutomatic(std::string title, std::string directory, DownloadEntry::WorkFn work, const AutomaticDownloadKey& key);

    void Remove(int64_t entryId);
    BatchRemoveResult RemoveMany(const std::vector<int64_t>& entryIds);
    void CancelMany(const std::vector<int64_t>& entryIds);
    void PauseMany(const std::vector<int64_t>& entryIds);
    void ResumeMany(const std::vector<int64_t>& entryIds);
    void RetryMany(const std::vector<int64_t>& entryIds);
    std::shared_ptr<DownloadEntry> Find(int64_t entryId) const;
    std::vector<DownloadEntrySnapshot> Snapshots() const;
    std::vector<std::shared_ptr<DownloadEntry>> EntriesForBackupRule(int64_t ruleId) const;
    bool HasActive() const;
    std::optional<std::string> HistoryWarning() const;

    void SaveHistory();
    void NotifyChanged();
    void NotifyConcurrencyChanged();
    int AddListener(std::function<void()> cb);
    void RemoveListener(int id);
    void CancelAllAndWait();

    int WorkerCountForTest() const;

private:
    friend class DownloadEntry;
    struct PendingJob {
        std::shared_ptr<DownloadEntry> entry;
        int generation = 0;
        std::shared_ptr<TransferControl> control;
        DownloadEntry::WorkFn work;
    };

    static int EffectiveWorkerLimit();
    void SubmitJob(std::shared_ptr<DownloadEntry> entry, int generation, std::shared_ptr<TransferControl> control, DownloadEntry::WorkFn work);
    void EnsureWorkersLocked();
    void WorkerLoop();

    std::filesystem::path historyPath_;
    mutable std::mutex mu_;
    std::mutex historyWriteMu_;
    int64_t nextId_ = 1;
    std::vector<std::shared_ptr<DownloadEntry>> items_;
    std::map<AutomaticDownloadKey, std::shared_ptr<DownloadEntry>> automaticEntries_;
    bool historyReadable_ = true;
    std::optional<std::string> historyWarning_;
    int nextListenerId_ = 1;
    std::vector<std::pair<int, std::function<void()>>> listeners_;

    mutable std::mutex dispatchMu_;
    std::condition_variable dispatchCv_;
    std::deque<PendingJob> pending_;
    std::vector<std::thread> workers_;
    int activeWorkers_ = 0;
    bool shuttingDown_ = false;
};

} // namespace bili
