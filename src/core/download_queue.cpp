#include "core/download_queue.hpp"
#include "core/localizer.hpp"
#include "core/media_download.hpp"
#include "core/utf8.hpp"

#include <json.hpp>
#include <algorithm>
#include <cstdio>
#include <set>
#include <stdexcept>
#include <unordered_set>

namespace bili {

namespace {
bool IsActiveState(DownloadState s) {
    return s == DownloadState::Waiting || s == DownloadState::Running || s == DownloadState::Paused || s == DownloadState::Canceling;
}
} // namespace

DownloadEntry::DownloadEntry(DownloadQueue& queue, int64_t id, std::string title, std::string destination, WorkFn work, std::optional<int64_t> backupRuleId)
    : queue_(queue), id_(id), backupRuleId_(backupRuleId), title_(std::move(title)), destination_(std::move(destination)), work_(std::move(work)) {}

DownloadEntry::~DownloadEntry() = default;

DownloadEntrySnapshot DownloadEntry::Snapshot() const {
    std::lock_guard lock(mu_);
    DownloadEntrySnapshot s;
    s.id = id_;
    s.title = title_;
    s.destination = destination_;
    s.state = state_;
    s.backupRuleId = backupRuleId_;
    s.isActive = IsActiveState(state_);
    s.canPause = (state_ == DownloadState::Waiting || state_ == DownloadState::Running) && control_ && control_->CanPause();
    s.canRetry = !retired_ && (state_ == DownloadState::Failed || state_ == DownloadState::Canceled || state_ == DownloadState::Skipped);

    if (state_ == DownloadState::Running) {
        s.stateText = Localizer::Dynamic(detail_);
    } else {
        const char* st = "完成";
        switch (state_) {
            case DownloadState::Waiting: st = "排队中"; break;
            case DownloadState::Paused: st = "已暂停"; break;
            case DownloadState::Canceling: st = "正在取消"; break;
            case DownloadState::Failed: st = "失败"; break;
            case DownloadState::Canceled: st = "已取消"; break;
            case DownloadState::Skipped: st = "已跳过"; break;
            case DownloadState::Completed: st = "完成"; break;
            default: break;
        }
        s.stateText = Localizer::Translate(st);
        if (state_ == DownloadState::Failed && !detail_.empty()) {
            s.stateText = Localizer::Dynamic(detail_);
        }
    }

    if (state_ == DownloadState::Completed) {
        s.percent = 100.0;
    } else if (transfer_ && transfer_->total > 0) {
        s.percent = std::clamp(100.0 * static_cast<double>(transfer_->completed) / static_cast<double>(transfer_->total), 0.0, 100.0);
    }

    if (transfer_ && transfer_->total > 0) {
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "%s %.1f/%.1f MiB",
                      Localizer::Translate(transfer_->stage).c_str(),
                      static_cast<double>(transfer_->completed) / 1048576.0,
                      static_cast<double>(transfer_->total) / 1048576.0);
        s.progressText = buf;
    }
    if (transfer_ && transfer_->bytesPerSecond > 0 && state_ == DownloadState::Running) {
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), "%.2f MiB/s", static_cast<double>(transfer_->bytesPerSecond) / 1048576.0);
        s.speedText = buf;
    }
    if (transfer_ && state_ == DownloadState::Running) {
        s.connectionsText = std::to_string(transfer_->connections);
    }
    if (transfer_ && transfer_->total > 0 && transfer_->bytesPerSecond > 0 && state_ == DownloadState::Running) {
        double rem = std::clamp(static_cast<double>(transfer_->total - transfer_->completed) / static_cast<double>(transfer_->bytesPerSecond), 0.0, 359999.0);
        int totalSec = static_cast<int>(rem);
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", totalSec / 3600, (totalSec % 3600) / 60, totalSec % 60);
        s.etaText = buf;
    }
    return s;
}

bool DownloadEntry::IsActive() const { std::lock_guard lock(mu_); return IsActiveState(state_); }
bool DownloadEntry::CanRetry() const { std::lock_guard lock(mu_); return !retired_ && (state_ == DownloadState::Failed || state_ == DownloadState::Canceled || state_ == DownloadState::Skipped); }
DownloadState DownloadEntry::State() const { std::lock_guard lock(mu_); return state_; }
std::string DownloadEntry::Destination() const { std::lock_guard lock(mu_); return destination_; }

void DownloadEntry::NotifyChanged() { queue_.NotifyChanged(); }

void DownloadEntry::Restart(std::string title, std::string destination, WorkFn newWork) {
    {
        std::lock_guard lock(mu_);
        title_ = std::move(title);
        destination_ = std::move(destination);
        work_ = std::move(newWork);
    }
    Start();
}

bool DownloadEntry::StartNoNotify() {
    std::shared_ptr<TransferControl> current;
    int generation = 0;
    WorkFn workCopy;
    {
        std::lock_guard lock(mu_);
        if (retired_ || executing_ || queued_ ||
            !(state_ == DownloadState::Waiting || state_ == DownloadState::Failed || state_ == DownloadState::Canceled || state_ == DownloadState::Skipped)) {
            return false;
        }
        transfer_.reset();
        state_ = DownloadState::Waiting;
        detail_ = "等待下载任务…";
        pausedWhileWaiting_ = false;
        generation = ++attempt_;
        current = std::make_shared<TransferControl>();
        control_ = current;
        queued_ = true;
        workCopy = work_;
    }

    auto self = shared_from_this();
    current->onIdentity = [self, generation](const std::string& name, const std::string& path) {
        {
            std::lock_guard lock(self->mu_);
            if (self->attempt_ != generation) return;
            self->title_ = name;
            self->destination_ = path;
        }
        self->NotifyChanged();
    };
    current->onProgress = [self, generation](const TransferProgress& p) {
        {
            std::lock_guard lock(self->mu_);
            if (self->attempt_ != generation) return;
            if (self->state_ == DownloadState::Running || self->state_ == DownloadState::Waiting) {
                self->transfer_ = p;
                self->state_ = DownloadState::Running;
            }
        }
        self->NotifyChanged();
    };

    queue_.SubmitJob(std::move(self), generation, std::move(current), std::move(workCopy));
    return true;
}

void DownloadEntry::Start() {
    if (StartNoNotify()) NotifyChanged();
}

DownloadEntry::BeginStatus DownloadEntry::BeginExecution(int generation) {
    std::lock_guard lock(mu_);
    if (attempt_ != generation) return BeginStatus::Skip;
    queued_ = false;
    if (state_ == DownloadState::Canceled) {
        return BeginStatus::Skip;
    }
    if (retired_ || state_ == DownloadState::Canceling) {
        state_ = DownloadState::Canceled;
        detail_ = "已取消";
        transfer_.reset();
        pausedWhileWaiting_ = false;
        doneCv_.notify_all();
        return BeginStatus::CanceledEarly;
    }
    if (state_ == DownloadState::Paused) {
        pausedWhileWaiting_ = true;
        return BeginStatus::PausedWhileWaiting;
    }
    if (state_ != DownloadState::Waiting) {
        return BeginStatus::Skip;
    }
    executing_ = true;
    return BeginStatus::Run;
}

void DownloadEntry::RunOnWorker(int generation, std::shared_ptr<TransferControl> current, WorkFn workCopy) {
    auto self = shared_from_this();
    auto report = [self, generation](const std::string& msg) {
        {
            std::lock_guard lock(self->mu_);
            if (self->attempt_ != generation) return;
            if (self->state_ == DownloadState::Waiting || self->state_ == DownloadState::Running) {
                if (self->state_ == DownloadState::Waiting && msg != "等待下载任务…") {
                    self->state_ = DownloadState::Running;
                }
                self->detail_ = msg;
            }
        }
        self->NotifyChanged();
    };

    bool shouldSaveHistory = false;
    try {
        std::string output = workCopy(*current, report);
        bool skipped = current->IsSkipped();
        {
            std::lock_guard lock(mu_);
            if (attempt_ == generation) {
                if (!output.empty()) destination_ = output;
                state_ = skipped ? DownloadState::Skipped : DownloadState::Completed;
                detail_ = skipped ? "已跳过" : "下载完成";
                transfer_.reset();
                shouldSaveHistory = !skipped;
            }
            executing_ = false;
            doneCv_.notify_all();
        }
    } catch (const std::exception& ex) {
        std::lock_guard lock(mu_);
        if (attempt_ == generation) {
            if (current->IsCanceled()) {
                state_ = DownloadState::Canceled;
                detail_ = "已取消";
            } else {
                state_ = DownloadState::Failed;
                detail_ = std::string("下载失败：") + ex.what();
            }
            transfer_.reset();
        }
        executing_ = false;
        doneCv_.notify_all();
    } catch (...) {
        std::lock_guard lock(mu_);
        if (attempt_ == generation) {
            state_ = current->IsCanceled() ? DownloadState::Canceled : DownloadState::Failed;
            detail_ = current->IsCanceled() ? "已取消" : "下载失败：未知错误";
            transfer_.reset();
        }
        executing_ = false;
        doneCv_.notify_all();
    }

    if (shouldSaveHistory) queue_.SaveHistory();
    NotifyChanged();
}

bool DownloadEntry::PauseNoNotify() {
    std::lock_guard lock(mu_);
    if ((state_ == DownloadState::Waiting || state_ == DownloadState::Running) && control_ && control_->Pause()) {
        pausedWhileWaiting_ = (state_ == DownloadState::Waiting && !executing_);
        state_ = DownloadState::Paused;
        return true;
    }
    return false;
}

void DownloadEntry::Pause() {
    if (PauseNoNotify()) NotifyChanged();
}

bool DownloadEntry::ResumeNoNotify() {
    bool changed = false;
    bool resubmit = false;
    int generation = 0;
    std::shared_ptr<TransferControl> current;
    WorkFn workCopy;
    {
        std::lock_guard lock(mu_);
        if (state_ == DownloadState::Paused) {
            bool wasWaiting = pausedWhileWaiting_;
            state_ = wasWaiting ? DownloadState::Waiting : DownloadState::Running;
            if (control_) control_->Resume();
            if (wasWaiting && !queued_ && !executing_) {
                queued_ = true;
                pausedWhileWaiting_ = false;
                resubmit = true;
                generation = attempt_;
                current = control_;
                workCopy = work_;
            } else {
                pausedWhileWaiting_ = false;
            }
            changed = true;
        }
    }
    if (resubmit && current) {
        queue_.SubmitJob(shared_from_this(), generation, std::move(current), std::move(workCopy));
    }
    return changed;
}

void DownloadEntry::Resume() {
    if (ResumeNoNotify()) NotifyChanged();
}

bool DownloadEntry::CancelNoNotify() {
    std::lock_guard lock(mu_);
    if (state_ == DownloadState::Waiting || state_ == DownloadState::Running || state_ == DownloadState::Paused) {
        if (control_) control_->Cancel();
        if (!executing_) {
            state_ = DownloadState::Canceled;
            detail_ = "已取消";
            queued_ = false;
            pausedWhileWaiting_ = false;
            transfer_.reset();
            doneCv_.notify_all();
        } else {
            state_ = DownloadState::Canceling;
        }
        return true;
    }
    return false;
}

void DownloadEntry::Cancel() {
    if (CancelNoNotify()) NotifyChanged();
}

bool DownloadEntry::TryGetCompletedRecord(std::string& titleOut, std::string& destinationOut) const {
    std::lock_guard lock(mu_);
    if (state_ != DownloadState::Completed) return false;
    titleOut = title_;
    destinationOut = destination_;
    return true;
}

void DownloadEntry::Retry() { Start(); }

void DownloadEntry::Retire() {
    {
        std::lock_guard lock(mu_);
        retired_ = true;
    }
    Cancel();
}

void DownloadEntry::MarkCompleted() {
    std::lock_guard lock(mu_);
    state_ = DownloadState::Completed;
    detail_ = "下载完成";
    doneCv_.notify_all();
}

void DownloadEntry::WaitCompletion() {
    std::unique_lock lock(mu_);
    doneCv_.wait(lock, [&] { return !executing_ && !IsActiveState(state_); });
}

DownloadQueue& DownloadQueue::Shared() {
    static DownloadQueue instance;
    static std::once_flag regOnce;
    std::call_once(regOnce, [] {
        MediaDownload::SetOptionsChangedCallback([] {
            DownloadQueue::Shared().NotifyConcurrencyChanged();
        });
    });
    return instance;
}

int DownloadQueue::EffectiveWorkerLimit() {
    int configured = MediaDownload::CurrentOptions().maxConcurrentTasks;
    if (configured <= 0) return 8;
    return std::clamp(configured, 1, 32);
}

DownloadQueue::DownloadQueue(std::optional<std::filesystem::path> historyPath) {
    historyPath_ = historyPath.value_or(LocalAppDataDir() / L"BiliDesktop" / L"download-history.json");
    if (!std::filesystem::exists(historyPath_)) return;
    try {
        auto arr = nlohmann::json::parse(ReadAllTextUtf8(historyPath_));
        if (!arr.is_array()) throw std::runtime_error("invalid");
        std::set<std::string> seen;
        for (const auto& item : arr) {
            if (!item.is_object() || !item.contains("Title") || !item.contains("Path")) throw std::runtime_error("invalid");
            std::string title = item["Title"].get<std::string>();
            std::string path = item["Path"].get<std::string>();
            if (Trim(title).empty() || Trim(path).empty() || !PathFromUtf8(path).is_absolute()) throw std::runtime_error("invalid");
            std::string full = PathToUtf8(std::filesystem::absolute(PathFromUtf8(path)));
            if (!seen.insert(ToLowerAscii(full)).second) continue;
            auto entry = std::make_shared<DownloadEntry>(*this, nextId_++, title, full, [](TransferControl&, const std::function<void(const std::string&)>&) { return std::string(); });
            entry->MarkCompleted();
            items_.push_back(std::move(entry));
        }
    } catch (...) {
        historyReadable_ = false;
        historyWarning_ = "下载历史无法读取，原文件已保留；本次完成记录不会写入。";
    }
}

DownloadQueue::~DownloadQueue() {
    CancelAllAndWait();
    std::vector<std::thread> toJoin;
    {
        std::lock_guard lock(dispatchMu_);
        shuttingDown_ = true;
        pending_.clear();
        toJoin = std::move(workers_);
    }
    dispatchCv_.notify_all();
    for (auto& t : toJoin) {
        if (t.joinable()) t.join();
    }
}

void DownloadQueue::EnsureWorkersLocked() {
    int limit = EffectiveWorkerLimit();
    int desired = std::min<int>(limit, static_cast<int>(pending_.size()) + activeWorkers_);
    while (static_cast<int>(workers_.size()) < desired && !shuttingDown_) {
        workers_.emplace_back([this] { WorkerLoop(); });
    }
}

void DownloadQueue::SubmitJob(std::shared_ptr<DownloadEntry> entry, int generation, std::shared_ptr<TransferControl> control, DownloadEntry::WorkFn work) {
    {
        std::lock_guard lock(dispatchMu_);
        if (shuttingDown_) return;
        pending_.push_back(PendingJob{std::move(entry), generation, std::move(control), std::move(work)});
        EnsureWorkersLocked();
    }
    dispatchCv_.notify_one();
}

void DownloadQueue::NotifyConcurrencyChanged() {
    {
        std::lock_guard lock(dispatchMu_);
        if (shuttingDown_) return;
        EnsureWorkersLocked();
    }
    dispatchCv_.notify_all();
}

int DownloadQueue::WorkerCountForTest() const {
    std::lock_guard lock(dispatchMu_);
    return static_cast<int>(workers_.size());
}

void DownloadQueue::WorkerLoop() {
    for (;;) {
        PendingJob job;
        {
            std::unique_lock lock(dispatchMu_);
            dispatchCv_.wait(lock, [&] {
                if (shuttingDown_) return true;
                return !pending_.empty() && activeWorkers_ < EffectiveWorkerLimit();
            });
            if (shuttingDown_) return;
            job = std::move(pending_.front());
            pending_.pop_front();
            ++activeWorkers_;
        }

        auto status = job.entry->BeginExecution(job.generation);
        if (status == DownloadEntry::BeginStatus::Run) {
            job.entry->RunOnWorker(job.generation, std::move(job.control), std::move(job.work));
        } else if (status == DownloadEntry::BeginStatus::CanceledEarly) {
            job.entry->NotifyChanged();
        }

        {
            std::lock_guard lock(dispatchMu_);
            --activeWorkers_;
        }
        dispatchCv_.notify_all();
    }
}

std::shared_ptr<DownloadEntry> DownloadQueue::Enqueue(std::string title, std::string path, DownloadEntry::WorkFn work, std::optional<int64_t> backupRuleId) {
    std::shared_ptr<DownloadEntry> entry;
    {
        std::lock_guard lock(mu_);
        entry = std::make_shared<DownloadEntry>(*this, nextId_++, std::move(title), std::move(path), std::move(work), backupRuleId);
        items_.insert(items_.begin(), entry);
    }
    entry->Start();
    return entry;
}

std::shared_ptr<DownloadEntry> DownloadQueue::EnqueueAutomatic(std::string title, std::string directory, DownloadEntry::WorkFn work, const AutomaticDownloadKey& key) {
    std::shared_ptr<DownloadEntry> existing;
    {
        std::lock_guard lock(mu_);
        auto it = automaticEntries_.find(key);
        if (it != automaticEntries_.end()) existing = it->second;
    }
    if (existing) {
        if (existing->IsActive()) return existing;
        if (existing->CanRetry()) {
            existing->Restart(std::move(title), std::move(directory), std::move(work));
            return existing;
        }
    }
    std::shared_ptr<DownloadEntry> entry;
    {
        std::lock_guard lock(mu_);
        entry = std::make_shared<DownloadEntry>(*this, nextId_++, std::move(title), std::move(directory), std::move(work), key.isKeyword ? std::nullopt : std::optional<int64_t>(key.ruleId));
        automaticEntries_[key] = entry;
        items_.insert(items_.begin(), entry);
    }
    entry->Start();
    return entry;
}

void DownloadQueue::Remove(int64_t entryId) {
    auto res = RemoveMany({entryId});
    if (res.skippedActive > 0) throw std::runtime_error("请先取消下载。");
}

BatchRemoveResult DownloadQueue::RemoveMany(const std::vector<int64_t>& entryIds) {
    BatchRemoveResult res;
    if (entryIds.empty()) return res;
    std::unordered_set<int64_t> targetIds(entryIds.begin(), entryIds.end());
    std::unordered_set<const DownloadEntry*> removedPtrs;
    std::vector<std::shared_ptr<DownloadEntry>> removedEntries;
    bool removedCompleted = false;
    {
        std::lock_guard lock(mu_);
        std::vector<std::shared_ptr<DownloadEntry>> kept;
        kept.reserve(items_.size());
        for (auto& item : items_) {
            if (!targetIds.contains(item->Id())) {
                kept.push_back(std::move(item));
                continue;
            }
            auto st = item->State();
            if (IsActiveState(st)) {
                ++res.skippedActive;
                kept.push_back(std::move(item));
                continue;
            }
            if (st == DownloadState::Completed) removedCompleted = true;
            removedPtrs.insert(item.get());
            removedEntries.push_back(std::move(item));
            ++res.removed;
        }
        items_ = std::move(kept);
        if (res.removed > 0) {
            for (auto it = automaticEntries_.begin(); it != automaticEntries_.end();) {
                if (removedPtrs.contains(it->second.get())) it = automaticEntries_.erase(it);
                else ++it;
            }
        }
    }
    removedEntries.clear();
    if (res.removed > 0) {
        if (removedCompleted) SaveHistory();
        NotifyChanged();
    }
    return res;
}

void DownloadQueue::CancelMany(const std::vector<int64_t>& entryIds) {
    if (entryIds.empty()) return;
    std::unordered_set<int64_t> targetIds(entryIds.begin(), entryIds.end());
    std::vector<std::shared_ptr<DownloadEntry>> targets;
    {
        std::lock_guard lock(mu_);
        for (const auto& item : items_) {
            if (targetIds.contains(item->Id())) targets.push_back(item);
        }
    }
    bool anyChanged = false;
    for (const auto& e : targets) {
        if (e->CancelNoNotify()) anyChanged = true;
    }
    if (anyChanged) {
        {
            std::lock_guard dlock(dispatchMu_);
            std::erase_if(pending_, [&targetIds](const PendingJob& j) {
                return j.entry && targetIds.contains(j.entry->Id());
            });
        }
        NotifyChanged();
    }
}

void DownloadQueue::PauseMany(const std::vector<int64_t>& entryIds) {
    if (entryIds.empty()) return;
    std::unordered_set<int64_t> targetIds(entryIds.begin(), entryIds.end());
    std::vector<std::shared_ptr<DownloadEntry>> targets;
    {
        std::lock_guard lock(mu_);
        for (const auto& item : items_) {
            if (targetIds.contains(item->Id())) targets.push_back(item);
        }
    }
    bool anyChanged = false;
    for (const auto& e : targets) {
        if (e->PauseNoNotify()) anyChanged = true;
    }
    if (anyChanged) NotifyChanged();
}

void DownloadQueue::ResumeMany(const std::vector<int64_t>& entryIds) {
    if (entryIds.empty()) return;
    std::unordered_set<int64_t> targetIds(entryIds.begin(), entryIds.end());
    std::vector<std::shared_ptr<DownloadEntry>> targets;
    {
        std::lock_guard lock(mu_);
        for (const auto& item : items_) {
            if (targetIds.contains(item->Id())) targets.push_back(item);
        }
    }
    bool anyChanged = false;
    for (const auto& e : targets) {
        if (e->ResumeNoNotify()) anyChanged = true;
    }
    if (anyChanged) NotifyChanged();
}

void DownloadQueue::RetryMany(const std::vector<int64_t>& entryIds) {
    if (entryIds.empty()) return;
    std::unordered_set<int64_t> targetIds(entryIds.begin(), entryIds.end());
    std::vector<std::shared_ptr<DownloadEntry>> targets;
    {
        std::lock_guard lock(mu_);
        for (const auto& item : items_) {
            if (targetIds.contains(item->Id())) targets.push_back(item);
        }
    }
    bool anyChanged = false;
    for (const auto& e : targets) {
        if (e->StartNoNotify()) anyChanged = true;
    }
    if (anyChanged) NotifyChanged();
}

std::shared_ptr<DownloadEntry> DownloadQueue::Find(int64_t entryId) const {
    std::lock_guard lock(mu_);
    for (const auto& item : items_) {
        if (item->Id() == entryId) return item;
    }
    return nullptr;
}

std::vector<DownloadEntrySnapshot> DownloadQueue::Snapshots() const {
    std::vector<std::shared_ptr<DownloadEntry>> copy;
    {
        std::lock_guard lock(mu_);
        copy = items_;
    }
    std::vector<DownloadEntrySnapshot> out;
    out.reserve(copy.size());
    for (const auto& item : copy) out.push_back(item->Snapshot());
    return out;
}

std::vector<std::shared_ptr<DownloadEntry>> DownloadQueue::EntriesForBackupRule(int64_t ruleId) const {
    std::vector<std::shared_ptr<DownloadEntry>> out;
    std::lock_guard lock(mu_);
    for (const auto& item : items_) {
        if (item->BackupRuleId() == ruleId) out.push_back(item);
    }
    return out;
}

bool DownloadQueue::HasActive() const {
    std::vector<std::shared_ptr<DownloadEntry>> copy;
    {
        std::lock_guard lock(mu_);
        copy = items_;
    }
    for (const auto& item : copy) {
        if (item->IsActive()) return true;
    }
    return false;
}

std::optional<std::string> DownloadQueue::HistoryWarning() const {
    std::lock_guard lock(mu_);
    return historyWarning_;
}

void DownloadQueue::SaveHistory() {
    std::lock_guard writeLock(historyWriteMu_);
    nlohmann::json arr = nlohmann::json::array();
    {
        std::lock_guard lock(mu_);
        if (!historyReadable_) return;
        std::set<std::string> seen;
        std::string title, dest;
        for (const auto& item : items_) {
            if (!item->TryGetCompletedRecord(title, dest)) continue;
            if (Trim(dest).empty()) continue;
            std::string full = PathToUtf8(std::filesystem::absolute(PathFromUtf8(dest)));
            if (!seen.insert(ToLowerAscii(full)).second) continue;
            arr.push_back({{"Title", title}, {"Path", full}});
        }
    }
    try {
        WriteAllTextAtomic(historyPath_, arr.dump());
        std::lock_guard lock(mu_);
        historyWarning_.reset();
    } catch (...) {
        std::lock_guard lock(mu_);
        historyWarning_ = "下载历史保存失败，请检查目录权限。";
    }
}

void DownloadQueue::NotifyChanged() {
    std::vector<std::function<void()>> cbs;
    {
        std::lock_guard lock(mu_);
        for (const auto& [id, fn] : listeners_) cbs.push_back(fn);
    }
    for (const auto& cb : cbs) if (cb) cb();
}

int DownloadQueue::AddListener(std::function<void()> cb) {
    std::lock_guard lock(mu_);
    int id = nextListenerId_++;
    listeners_.emplace_back(id, std::move(cb));
    return id;
}

void DownloadQueue::RemoveListener(int id) {
    std::lock_guard lock(mu_);
    std::erase_if(listeners_, [id](const auto& p) { return p.first == id; });
}

void DownloadQueue::CancelAllAndWait() {
    std::vector<std::shared_ptr<DownloadEntry>> copy;
    {
        std::lock_guard lock(mu_);
        copy = items_;
    }
    for (const auto& item : copy) item->CancelNoNotify();
    {
        std::lock_guard dlock(dispatchMu_);
        pending_.clear();
    }
    for (const auto& item : copy) item->WaitCompletion();
}

} // namespace bili
