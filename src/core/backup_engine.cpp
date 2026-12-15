#include "core/backup_engine.hpp"
#include "core/download_naming.hpp"
#include "core/media_download.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

namespace bili {

namespace {

bool IsInsideDirectory(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    std::error_code ec;
    auto absRoot = std::filesystem::weakly_canonical(root, ec);
    auto absCand = std::filesystem::weakly_canonical(candidate, ec);
    if (ec) return false;
    auto rel = absCand.lexically_relative(absRoot);
    if (rel.empty()) return false;
    auto first = *rel.begin();
    return first != L".." && !rel.is_absolute();
}

std::filesystem::path AvailablePath(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return path;
    auto dir = path.parent_path();
    auto stem = PathToUtf8(path.stem());
    auto ext = PathToUtf8(path.extension());
    for (int n = 1; ; ++n) {
        auto cand = dir / PathFromUtf8(stem + "-恢复-" + std::to_string(n) + ext);
        if (!std::filesystem::exists(cand)) return cand;
    }
}

bool HasReparsePointInChain(const std::filesystem::path& root, const std::filesystem::path& target) {
    std::filesystem::path cur = target.parent_path();
    auto normRoot = ToLowerAscii(PathToUtf8(std::filesystem::absolute(root)));
    while (!cur.empty()) {
        DWORD attrs = GetFileAttributesW(cur.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
        if (ToLowerAscii(PathToUtf8(std::filesystem::absolute(cur))) == normRoot) break;
        auto parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return false;
}

} // namespace

BackupEngine::BackupEngine(BackupStore& store, BiliApi& api, DownloadQueue& queue)
    : store_(store), api_(api), queue_(queue) {}

BackupEngine::~BackupEngine() {
    StopScheduler();
}

std::filesystem::path BackupEngine::FolderDirectory(const std::filesystem::path& root, const std::string& title, int64_t folderId) {
    return root / PathFromUtf8(DownloadNaming::SafeComponent(title) + " [" + std::to_string(folderId) + "]");
}

std::filesystem::path BackupEngine::FolderDirectory(const BackupRule& rule) {
    return FolderDirectory(PathFromUtf8(rule.directory), rule.folderTitle, rule.folderId);
}

void BackupEngine::SetOnChanged(std::function<void()> cb) {
    std::lock_guard lock(cbMutex_);
    onChanged_ = std::move(cb);
}

void BackupEngine::NotifyChanged() {
    std::function<void()> cb;
    {
        std::lock_guard lock(cbMutex_);
        cb = onChanged_;
    }
    if (cb) cb();
}

void BackupEngine::StartScheduler() {
    if (scheduler_.joinable()) return;
    stopping_.store(false);
    scheduler_ = std::thread([this] {
        while (!stopping_.load()) {
            try {
                RunDueOnce(&stopping_);
            } catch (...) {}
            for (int i = 0; i < 60 && !stopping_.load(); ++i) {
                if (wake_.exchange(false)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
        }
    });
}

void BackupEngine::StopScheduler() {
    stopping_.store(true);
    if (scheduler_.joinable()) scheduler_.join();
}

void BackupEngine::TriggerCheckNow() {
    wake_.store(true);
}

bool BackupEngine::IsComplete(const std::filesystem::path& path, std::optional<double> duration, const std::atomic<bool>* cancel, const std::function<MediaStreams()>& getStreams) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return false;
    auto lenBefore = std::filesystem::file_size(path, ec);
    if (ec || lenBefore == 0) return false;
    auto wtBefore = std::filesystem::last_write_time(path, ec).time_since_epoch().count();
    auto full = PathToUtf8(std::filesystem::absolute(path));
    int64_t session = api_.SessionVersion();
    VerifyKey key{lenBefore, wtBefore, duration.value_or(-1.0), session};

    {
        std::lock_guard lock(cacheMutex_);
        auto it = verifiedCache_.find(ToLowerAscii(full));
        if (it != verifiedCache_.end() && it->second == key) return true;
    }

    if (!MediaDownload::ValidateCompleteVideo(path, duration, cancel, true)) {
        if (!MediaDownload::ValidateCompleteVideo(path, duration, cancel, false)) return false;
        auto streams = getStreams();
        if (streams.isPreview || streams.video.empty() || !streams.audio.empty() || api_.SessionVersion() != session) return false;
    }

    auto lenAfter = std::filesystem::file_size(path, ec);
    auto wtAfter = std::filesystem::last_write_time(path, ec).time_since_epoch().count();
    if (ec || lenAfter != lenBefore || wtAfter != wtBefore) return false;

    {
        std::lock_guard lock(cacheMutex_);
        verifiedCache_[ToLowerAscii(full)] = key;
    }
    return true;
}

void BackupEngine::RunDueOnce(const std::atomic<bool>* cancel) {
    std::unique_lock lock(runMutex_, std::try_to_lock);
    if (!lock.owns_lock()) return;

    auto now = UnixNowSeconds();
    for (const auto& rule : store_.List()) {
        if (cancel && cancel->load()) return;
        if (!rule.enabled || rule.nextRun > now) continue;
        if (!store_.Enabled(rule.id)) continue;
        RunRule(rule, cancel);
    }
}

void BackupEngine::RunRule(const BackupRule& rule, const std::atomic<bool>* cancel) {
    auto update = [&](const std::string& status, std::optional<int64_t> next = std::nullopt) {
        store_.SetStatus(rule.id, status, next);
        NotifyChanged();
    };
    try {
        update("正在检查账号和收藏夹…");
        int64_t session = api_.SessionVersion();
        auto account = api_.GetAccountInfo(std::nullopt, cancel);
        if (api_.SessionVersion() != session) throw std::runtime_error("登录会话已变化，等待下次检查。");
        if (account.mid != rule.accountId) throw std::runtime_error("当前登录账号与规则所属账号不一致。");
        if (!std::filesystem::exists(PathFromUtf8(rule.directory))) throw std::runtime_error("备份目录不存在。");

        auto outDir = FolderDirectory(rule);
        std::filesystem::create_directories(outDir);
        auto favorites = api_.GetFavoriteContents(rule.folderId, nullptr, cancel);
        if (api_.SessionVersion() != session) throw std::runtime_error("登录会话已变化，等待下次检查。");

        struct BackupRunCounters {
            std::atomic<int> completed{0};
            std::atomic<int> existing{0};
            std::atomic<int> failed{0};
            std::mutex errMu;
            std::string firstError;
            void RecordError(const std::string& msg) {
                ++failed;
                std::lock_guard lock(errMu);
                if (firstError.empty()) firstError = msg;
            }
        };
        auto counters = std::make_shared<BackupRunCounters>();

        std::set<std::pair<std::string, int64_t>> scheduled;
        std::vector<std::shared_ptr<DownloadEntry>> queuedEntries;
        std::string ua = api_.UserAgent();

        for (const auto& fav : favorites.videos) {
            if (cancel && cancel->load()) return;
            if (!store_.Enabled(rule.id)) return;
            if (api_.SessionVersion() != session) throw std::runtime_error("登录会话已变化，等待下次检查。");
            try {
                auto video = api_.GetVideo(fav.bvid, cancel);
                if (video.pages.empty()) throw std::runtime_error("视频没有可访问的分 P。");
                for (size_t i = 0; i < video.pages.size(); ++i) {
                    if (cancel && cancel->load()) return;
                    if (!store_.Enabled(rule.id)) return;
                    const auto& page = video.pages[i];
                    if (!scheduled.insert({video.bvid, page.cid}).second) continue;

                    auto mp4Path = outDir / PathFromUtf8(BatchPolicy::FileName(video.bvid, static_cast<int>(i) + 1, page.label, false, false));
                    auto mkvPath = outDir / PathFromUtf8(BatchPolicy::FileName(video.bvid, static_cast<int>(i) + 1, page.label, false, true));

                    std::vector<std::string> candidates;
                    if (auto f = store_.FavoriteFile(rule.accountId, rule.folderId, video.bvid, page.cid)) candidates.push_back(*f);
                    if (auto c = store_.CompletedPath(rule.id, video.bvid, page.cid)) candidates.push_back(*c);
                    candidates.push_back(PathToUtf8(mp4Path));
                    candidates.push_back(PathToUtf8(mkvPath));

                    bool found = false;
                    std::set<std::string> seenCands;
                    for (const auto& cand : candidates) {
                        if (cand.empty() || !seenCands.insert(ToLowerAscii(cand)).second) continue;
                        auto cp = PathFromUtf8(cand);
                        if (!IsInsideDirectory(PathFromUtf8(rule.directory), cp)) continue;
                        if (!IsComplete(cp, page.durationSeconds, cancel, [&] { return api_.GetStreamsForPage(video.bvid, page, cancel); })) continue;
                        if (!store_.Enabled(rule.id)) return;
                        store_.MarkCompleted(rule.id, video.bvid, page.cid, cand);
                        store_.RecordFavoriteFile(rule.accountId, rule.folderId, video.bvid, page.cid, cand);
                        ++counters->existing;
                        found = true;
                        break;
                    }
                    if (found) continue;

                    update("正在备份 " + video.bvid + " P" + std::to_string(i + 1));
                    AutomaticDownloadKey key{false, rule.id, video.bvid, page.cid, PathToUtf8(outDir)};
                    auto entry = queue_.EnqueueAutomatic(video.title + " P" + std::to_string(i + 1), PathToUtf8(outDir),
                        [this, rule, video, page, mp4Path, mkvPath, session, ua, counters](TransferControl& ctrl, const std::function<void(const std::string&)>& report) -> std::string {
                            std::string outPath;
                            MediaDownload::InSlot([&] {
                                ctrl.WaitIfPaused();
                                for (const auto& cand : {mp4Path, mkvPath}) {
                                    if (IsComplete(cand, page.durationSeconds, &ctrl.CancelFlag(), [&] { return api_.GetStreamsForPage(video.bvid, page, &ctrl.CancelFlag()); })) {
                                        if (!store_.Enabled(rule.id)) return;
                                        store_.MarkCompleted(rule.id, video.bvid, page.cid, PathToUtf8(cand));
                                        store_.RecordFavoriteFile(rule.accountId, rule.folderId, video.bvid, page.cid, PathToUtf8(cand));
                                        ++counters->existing;
                                        ctrl.MarkSkipped();
                                        outPath = PathToUtf8(cand);
                                        return;
                                    }
                                }
                                for (int streamAttempt = 0; streamAttempt < 2; ++streamAttempt) {
                                    ctrl.WaitIfPaused();
                                    if (report) report(streamAttempt == 0 ? "正在获取视频下载地址…" : "正在刷新下载地址并重试…");
                                    auto streams = api_.GetStreamsForPage(video.bvid, page, &ctrl.CancelFlag());
                                    if (streams.isPreview) throw std::runtime_error("当前账号只能获取预览，未作为完整视频备份。");
                                    auto v = BatchPolicy::ChooseVideo(streams.video);
                                    if (!v) throw std::runtime_error("没有可用视频流。");
                                    auto a = BatchPolicy::ChooseAudio(streams.audio);
                                    auto chosen = AvailablePath((a && BatchPolicy::NeedsMatroska(*a)) ? mkvPath : mp4Path);
                                    outPath = PathToUtf8(chosen);
                                    if (ctrl.onIdentity) ctrl.onIdentity(video.title + " · " + page.label, outPath);
                                    if (!store_.Enabled(rule.id) || api_.SessionVersion() != session) throw std::runtime_error("下载规则或登录会话已变化，未启动任务。");

                                    std::optional<std::vector<std::string>> aUrls = a ? std::optional(a->AllUrls()) : std::nullopt;
                                    std::vector<LegacySegment> legacy = !v->legacySegments.empty() ? v->legacySegments : (a ? a->legacySegments : std::vector<LegacySegment>{});
                                    try {
                                        MediaDownload::DownloadWithinSlot(v->AllUrls(), aUrls, std::nullopt, chosen, ua, report, VideoProcessing::Copy, &ctrl, std::nullopt, legacy);
                                        if (!std::filesystem::exists(chosen)) throw std::runtime_error("下载完成后未找到输出文件。");
                                        store_.MarkCompleted(rule.id, video.bvid, page.cid, outPath);
                                        store_.RecordFavoriteFile(rule.accountId, rule.folderId, video.bvid, page.cid, outPath);
                                        ++counters->completed;
                                        return;
                                    } catch (const std::exception& ex) {
                                        if (ctrl.IsCanceled() || streamAttempt + 1 >= 2 || !MediaDownload::IsRetryableTransferError(ex.what())) throw;
                                        for (int w = 0; w < 50; ++w) {
                                            if (ctrl.IsCanceled()) throw std::runtime_error("已取消");
                                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                                        }
                                    }
                                }
                            }, &ctrl.CancelFlag(), [this, rule, session] { return store_.Enabled(rule.id) && api_.SessionVersion() == session; }, &ctrl);
                            return outPath;
                        }, key);
                    queuedEntries.push_back(entry);
                }
            } catch (const std::exception& ex) {
                if (cancel && cancel->load()) return;
                counters->RecordError(ex.what());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }

        for (auto& e : queuedEntries) {
            e->WaitCompletion();
            auto snap = e->Snapshot();
            if (snap.state == DownloadState::Failed) counters->RecordError(snap.stateText);
        }

        std::string firstError;
        {
            std::lock_guard lock(counters->errMu);
            firstError = counters->firstError;
        }
        std::string summary = "新增 " + std::to_string(counters->completed.load()) + "，失败 " + std::to_string(counters->failed.load()) +
                              "，已有完整 " + std::to_string(counters->existing.load()) + "，失效 " + std::to_string(favorites.invalid) +
                              "，其他类型 " + std::to_string(favorites.unsupported);
        if (!firstError.empty()) summary += "；" + firstError;
        int retryMin = counters->failed.load() > 0 ? std::min(rule.intervalMinutes, 15) : rule.intervalMinutes;
        update(summary, UnixNowSeconds() + static_cast<int64_t>(retryMin) * 60);
    } catch (const std::exception& ex) {
        if (cancel && cancel->load()) return;
        int retryMin = std::min(rule.intervalMinutes, 15);
        update(std::string("检查失败：") + ex.what(), UnixNowSeconds() + static_cast<int64_t>(retryMin) * 60);
    }
}

BackupRemovalResult BackupEngine::RemoveRules(const std::vector<BackupRule>& rules, bool deleteFiles) {
    BackupRemovalResult res;
    for (const auto& rule : rules) {
        try {
            store_.SetEnabled(rule.id, false);
            auto entries = queue_.EntriesForBackupRule(rule.id);
            for (auto& e : entries) e->Retire();
            for (auto& e : entries) e->WaitCompletion();

            if (deleteFiles) {
                auto paths = store_.CompletedPaths(rule.id);
                for (const auto& pStr : paths) {
                    auto p = PathFromUtf8(pStr);
                    if (!IsInsideDirectory(PathFromUtf8(rule.directory), p) || HasReparsePointInChain(PathFromUtf8(rule.directory), p)) {
                        throw std::runtime_error("拒绝删除目录外或符号链接路径：" + pStr);
                    }
                    std::error_code ec;
                    if (std::filesystem::exists(p, ec)) {
                        if (!std::filesystem::remove(p, ec) || ec) {
                            throw std::runtime_error("无法删除文件：" + pStr);
                        }
                        ++res.deletedFiles;
                    }
                    store_.ForgetFavoriteFile(rule.accountId, rule.folderId, pStr);
                }
            }
            store_.Remove(rule.id);
            ++res.deletedRules;
        } catch (const std::exception& ex) {
            res.error = ex.what();
            break;
        }
    }
    NotifyChanged();
    return res;
}

} // namespace bili
