#include "core/keyword_engine.hpp"
#include "core/download_naming.hpp"
#include "core/media_download.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>

namespace bili {

namespace {
bool ContainsIgnoreCase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    auto h = ToLowerAscii(haystack);
    auto n = ToLowerAscii(needle);
    return h.find(n) != std::string::npos;
}

bool IsRateLimitedMsg(const std::string& msg) {
    auto low = ToLowerAscii(msg);
    return low.find("http 412") != std::string::npos ||
           low.find("http 429") != std::string::npos ||
           msg.find("接口错误 -352") != std::string::npos ||
           msg.find("接口错误 -412") != std::string::npos ||
           msg.find("接口错误 -509") != std::string::npos ||
           msg.find("接口错误 -799") != std::string::npos;
}

int64_t RetryAt(const KeywordRule& rule, bool rateLimited) {
    int sec = std::max(rateLimited ? 300 : 60, std::min(rule.EffectiveIntervalSeconds(), 900));
    return UnixNowSeconds() + sec;
}

void SleepCancelable(int ms, const std::atomic<bool>* cancel) {
    int elapsed = 0;
    while (elapsed < ms) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        int step = std::min(50, ms - elapsed);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        elapsed += step;
    }
}

struct KeywordRunCounters {
    std::atomic<int> completed{0};
    std::atomic<int> failed{0};
    std::atomic<int> existing{0};
    std::mutex errMu;
    std::string firstError;

    void RecordError(const std::string& msg) {
        ++failed;
        std::lock_guard lock(errMu);
        if (firstError.empty()) firstError = msg;
    }
};

// Returns output path if newly downloaded, or empty string if skipped (already exists).
std::string DownloadKeywordPartWithinSlot(
    BackupStore& store,
    BiliApi& api,
    const KeywordRule& rule,
    const VideoInfo& video,
    const VideoPage& part,
    int number,
    const std::filesystem::path& dir,
    int64_t session,
    const std::string& ua,
    TransferControl& ctrl,
    const std::function<void(const std::string&)>& report,
    const std::shared_ptr<KeywordRunCounters>& counters) {
    ctrl.WaitIfPaused();
    auto legacyMp4 = PathFromUtf8(rule.directory) / PathFromUtf8(BatchPolicy::FileName(video.bvid, number, part.label, false, false));
    auto legacyMkv = PathFromUtf8(rule.directory) / PathFromUtf8(BatchPolicy::FileName(video.bvid, number, part.label, false, true));
    if (store.KeywordCompleted(rule.id, video.bvid, part.cid) ||
        std::filesystem::exists(legacyMp4) ||
        std::filesystem::exists(legacyMkv)) {
        ++counters->existing;
        return {};
    }

    for (int streamAttempt = 0; streamAttempt < 2; ++streamAttempt) {
        ctrl.WaitIfPaused();
        if (!store.KeywordEnabled(rule.id) || api.SessionVersion() != session) {
            throw std::runtime_error("下载规则或登录会话已变化，未启动任务。");
        }
        if (report) report(streamAttempt == 0 ? "正在获取视频下载地址…" : "正在刷新下载地址并重试…");
        auto streams = api.GetStreamsForPage(video.bvid, part, &ctrl.CancelFlag());
        if (streams.isPreview) throw std::runtime_error("当前账号只能获取预览，未作为完整视频下载。");
        auto v = BatchPolicy::ChooseVideo(streams.video);
        if (!v) throw std::runtime_error("没有可用视频流。");
        auto a = BatchPolicy::ChooseAudio(streams.audio);

        std::string base = KeywordPolicy::BaseName(video, part, number, *v);
        auto mp4 = dir / PathFromUtf8(base + ".mp4");
        auto mkv = dir / PathFromUtf8(base + ".mkv");
        if (std::filesystem::exists(mp4) || std::filesystem::exists(mkv)) {
            ++counters->existing;
            return {};
        }
        auto chosen = (a && BatchPolicy::NeedsMatroska(*a)) ? mkv : mp4;
        std::string outPath = PathToUtf8(chosen);
        std::string displayName = video.pages.size() > 1 ? (video.title + " · P" + std::to_string(number) + " " + part.label) : video.title;
        if (ctrl.onIdentity) ctrl.onIdentity(displayName, outPath);
        if (!store.KeywordEnabled(rule.id) || api.SessionVersion() != session) {
            throw std::runtime_error("下载规则或登录会话已变化，未启动任务。");
        }

        std::filesystem::create_directories(dir);
        std::optional<std::vector<std::string>> aUrls = a ? std::optional(a->AllUrls()) : std::nullopt;
        std::vector<LegacySegment> legacy = !v->legacySegments.empty()
            ? v->legacySegments
            : (a ? a->legacySegments : std::vector<LegacySegment>{});

        try {
            MediaDownload::DownloadWithinSlot(v->AllUrls(), aUrls, std::nullopt, chosen, ua, report, VideoProcessing::Copy, &ctrl, std::nullopt, legacy);
            if (!std::filesystem::exists(chosen)) throw std::runtime_error("下载完成后未找到输出文件。");
            store.MarkKeywordCompleted(rule.id, video.bvid, part.cid, outPath);
            ++counters->completed;
            return outPath;
        } catch (const std::exception& ex) {
            if (ctrl.IsCanceled() || streamAttempt + 1 >= 2 || !MediaDownload::IsRetryableTransferError(ex.what())) {
                throw;
            }
            if (std::filesystem::exists(chosen)) {
                ++counters->existing;
                return {};
            }
            SleepCancelable(2500, &ctrl.CancelFlag());
        }
    }
    return {};
}

} // namespace

bool KeywordPolicy::Matches(const SearchVideo& item, const KeywordRule& rule) {
    auto hasTerm = [&](const std::string& term) {
        return ContainsIgnoreCase(item.title, term) ||
               ContainsIgnoreCase(item.description, term) ||
               ContainsIgnoreCase(item.tags, term);
    };
    const auto& kws = rule.terms.empty() ? std::vector<std::string>{rule.keyword} : rule.terms;
    if (rule.matchMode == KeywordMatchMode::All) {
        return std::all_of(kws.begin(), kws.end(), hasTerm);
    }
    return std::any_of(kws.begin(), kws.end(), hasTerm);
}

std::filesystem::path KeywordPolicy::Folder(const KeywordRule& rule) {
    std::string first = rule.terms.empty() ? rule.keyword : rule.terms[0];
    return PathFromUtf8(rule.directory) / PathFromUtf8(DownloadNaming::SafeComponent("关键词-规则" + std::to_string(rule.id) + "-" + first));
}

std::string KeywordPolicy::BaseName(const VideoInfo& video, const VideoPage& part, int index, const VideoStream& stream) {
    std::string title = DownloadNaming::SafeComponent(video.title);
    if (DownloadNaming::NeedsFolder(video)) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "-%03d-", index);
        title += std::string(buf) + DownloadNaming::SafeComponent(part.label);
    }
    std::string codec = DownloadNaming::SafeComponent(stream.codec);
    if (codec.size() > 28) codec.resize(28);
    std::string suffix = "-" + StreamLabels::Video(stream.quality) + "-" + codec + "-CID" + std::to_string(part.cid);
    int maxLen = std::max(1, 100 - static_cast<int>(suffix.size()));
    std::wstring wTitle = ToWide(title);
    if (static_cast<int>(wTitle.size()) > maxLen) {
        wTitle.resize(static_cast<size_t>(maxLen));
        while (!wTitle.empty() && (wTitle.back() == L' ' || wTitle.back() == L'.')) wTitle.pop_back();
        title = ToUtf8(wTitle);
    }
    return DownloadNaming::SafeComponent(title + suffix);
}

KeywordEngine::KeywordEngine(BackupStore& store, BiliApi& api, DownloadQueue& queue)
    : store_(store), api_(api), queue_(queue) {}

KeywordEngine::~KeywordEngine() {
    StopScheduler();
}

void KeywordEngine::SetOnChanged(std::function<void()> cb) {
    std::lock_guard lock(cbMutex_);
    onChanged_ = std::move(cb);
}

void KeywordEngine::NotifyChanged() {
    std::function<void()> cb;
    {
        std::lock_guard lock(cbMutex_);
        cb = onChanged_;
    }
    if (cb) cb();
}

void KeywordEngine::StartScheduler() {
    if (scheduler_.joinable()) return;
    stopping_.store(false);
    scheduler_ = std::thread([this] {
        while (!stopping_.load()) {
            try {
                RunDueOnce(&stopping_);
            } catch (...) {}
            for (int i = 0; i < 40 && !stopping_.load(); ++i) {
                if (wake_.exchange(false)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
        }
    });
}

void KeywordEngine::StopScheduler() {
    stopping_.store(true);
    if (scheduler_.joinable()) scheduler_.join();
}

void KeywordEngine::TriggerCheckNow() {
    wake_.store(true);
}

void KeywordEngine::RunDueOnce(const std::atomic<bool>* cancel) {
    std::unique_lock lock(runMutex_, std::try_to_lock);
    if (!lock.owns_lock()) return;

    auto now = UnixNowSeconds();
    for (const auto& rule : store_.ListKeywords()) {
        if (cancel && cancel->load()) return;
        if (!rule.enabled || rule.nextRun > now) continue;
        if (store_.KeywordEnabled(rule.id)) RunRule(rule, cancel);
    }
}

void KeywordEngine::RunRule(const KeywordRule& rule, const std::atomic<bool>* cancel) {
    auto update = [&](const std::string& status, std::optional<int64_t> next = std::nullopt) {
        store_.SetKeywordStatus(rule.id, status, next);
        NotifyChanged();
    };
    auto counters = std::make_shared<KeywordRunCounters>();
    std::vector<std::shared_ptr<DownloadEntry>> queued;
    try {
        if (!std::filesystem::exists(PathFromUtf8(rule.directory))) throw std::runtime_error("下载目录不存在。");
        int64_t session = api_.SessionVersion();
        std::string ua = api_.UserAgent();
        std::set<std::string> seen;
        bool capped = false;
        int missingDates = 0;
        auto dir = KeywordPolicy::Folder(rule);

        const auto& terms = rule.terms.empty() ? std::vector<std::string>{rule.keyword} : rule.terms;

        for (const auto& term : terms) {
            for (int page = 1; page <= 50; ++page) {
                if (cancel && cancel->load()) return;
                if (!store_.KeywordEnabled(rule.id)) return;
                if (api_.SessionVersion() != session) throw std::runtime_error("登录会话已变化，等待下次检查。");

                if (lastSearchMs_ != 0) {
                    int64_t elapsed = UnixNowMillis() - lastSearchMs_;
                    if (elapsed < rule.queryDelayMs) {
                        SleepCancelable(static_cast<int>(rule.queryDelayMs - elapsed), cancel);
                    }
                }
                lastSearchMs_ = UnixNowMillis();

                update("正在搜索第 " + std::to_string(page) + " 页…");
                auto result = api_.SearchVideos(term, page, "pubdate", cancel);
                if (api_.SessionVersion() != session) throw std::runtime_error("登录会话已变化，等待下次检查。");

                bool allOlder = !result.items.empty();
                bool anyRecentOrUnknown = false;
                for (const auto& item : result.items) {
                    if (item.publishUnix <= 0) { ++missingDates; anyRecentOrUnknown = true; allOlder = false; }
                    else if (item.publishUnix >= rule.sinceUnix) { anyRecentOrUnknown = true; allOlder = false; }

                    if (!store_.KeywordEnabled(rule.id)) return;
                    if (item.publishUnix >= rule.sinceUnix && KeywordPolicy::Matches(item, rule) && seen.insert(item.bvid).second) {
                        if (!store_.KeywordHasAnyCompleted(rule.id, item.bvid)) {
                            // Brand-new matched video: defer GetVideo + GetStreams into the bounded download slot
                            // to avoid firing a huge burst of GetVideo requests during search.
                            std::string bvid = item.bvid;
                            std::string taskTitle = item.title.empty() ? bvid : item.title;
                            AutomaticDownloadKey key{true, rule.id, bvid, 0, PathToUtf8(dir)};
                            auto entry = queue_.EnqueueAutomatic(taskTitle, PathToUtf8(dir),
                                [this, rule, bvid, dir, session, ua, counters](TransferControl& ctrl, const std::function<void(const std::string&)>& report) -> std::string {
                                    std::string lastOut;
                                    MediaDownload::InSlot([&] {
                                        ctrl.WaitIfPaused();
                                        if (!store_.KeywordEnabled(rule.id) || api_.SessionVersion() != session) {
                                            throw std::runtime_error("下载规则或登录会话已变化，未启动任务。");
                                        }
                                        if (report) report("正在读取视频信息…");
                                        auto video = api_.GetVideo(bvid, &ctrl.CancelFlag());
                                        if (video.pages.empty()) throw std::runtime_error("视频没有可访问的分 P。");

                                        int downloadedParts = 0;
                                        int skippedParts = 0;
                                        std::string firstPartErr;
                                        for (size_t idx = 0; idx < video.pages.size(); ++idx) {
                                            ctrl.WaitIfPaused();
                                            if (!store_.KeywordEnabled(rule.id) || api_.SessionVersion() != session) {
                                                throw std::runtime_error("下载规则或登录会话已变化，未启动任务。");
                                            }
                                            try {
                                                auto partOut = DownloadKeywordPartWithinSlot(
                                                    store_, api_, rule, video, video.pages[idx], static_cast<int>(idx) + 1,
                                                    dir, session, ua, ctrl, report, counters);
                                                if (partOut.empty()) ++skippedParts;
                                                else { lastOut = std::move(partOut); ++downloadedParts; }
                                            } catch (const std::exception& ex) {
                                                if (ctrl.IsCanceled()) throw;
                                                if (firstPartErr.empty()) firstPartErr = ex.what();
                                            }
                                        }
                                        if (!firstPartErr.empty()) throw std::runtime_error(firstPartErr);
                                        if (downloadedParts == 0 && skippedParts > 0) ctrl.MarkSkipped();
                                    }, &ctrl.CancelFlag(), [this, rule, session] { return store_.KeywordEnabled(rule.id) && api_.SessionVersion() == session; }, &ctrl);
                                    return lastOut;
                                }, key);
                            queued.push_back(std::move(entry));
                        } else {
                            // Previously seen video: check whether any part is missing or deleted
                            try {
                                auto video = api_.GetVideo(item.bvid, cancel);
                                if (video.pages.empty()) throw std::runtime_error("视频没有可访问的分 P。");
                                for (size_t idx = 0; idx < video.pages.size(); ++idx) {
                                    if (!store_.KeywordEnabled(rule.id)) return;
                                    const auto& part = video.pages[idx];
                                    int number = static_cast<int>(idx) + 1;
                                    if (store_.KeywordCompleted(rule.id, video.bvid, part.cid)) continue;
                                    auto legacyMp4 = PathFromUtf8(rule.directory) / PathFromUtf8(BatchPolicy::FileName(video.bvid, number, part.label, false, false));
                                    auto legacyMkv = PathFromUtf8(rule.directory) / PathFromUtf8(BatchPolicy::FileName(video.bvid, number, part.label, false, true));
                                    if (std::filesystem::exists(legacyMp4) || std::filesystem::exists(legacyMkv)) { ++counters->existing; continue; }

                                    std::string taskTitle = video.pages.size() > 1 ? (video.title + " · P" + std::to_string(number) + " " + part.label) : video.title;
                                    AutomaticDownloadKey key{true, rule.id, video.bvid, part.cid, PathToUtf8(dir)};
                                    auto entry = queue_.EnqueueAutomatic(taskTitle, PathToUtf8(dir),
                                        [this, rule, video, part, number, dir, session, ua, counters](TransferControl& ctrl, const std::function<void(const std::string&)>& report) -> std::string {
                                            std::string outPath;
                                            MediaDownload::InSlot([&] {
                                                outPath = DownloadKeywordPartWithinSlot(
                                                    store_, api_, rule, video, part, number,
                                                    dir, session, ua, ctrl, report, counters);
                                                if (outPath.empty()) ctrl.MarkSkipped();
                                            }, &ctrl.CancelFlag(), [this, rule, session] { return store_.KeywordEnabled(rule.id) && api_.SessionVersion() == session; }, &ctrl);
                                            return outPath;
                                        }, key);
                                    queued.push_back(std::move(entry));
                                }
                            } catch (const std::exception& ex) {
                                if (cancel && cancel->load()) return;
                                counters->RecordError(ex.what());
                            }
                        }
                    }
                }
                if (result.items.empty() && page < result.pageCount) throw std::runtime_error("搜索分页提前结束，请重试。");
                if (page == 50 && result.pageCount >= 50 && anyRecentOrUnknown) capped = true;
                if (result.items.empty() || allOlder || page >= result.pageCount) break;
            }
        }

        if (!queued.empty()) {
            update("已匹配 " + std::to_string(seen.size()) + " 个视频，正在下载…");
        }
        for (auto& e : queued) {
            if (cancel && cancel->load()) return;
            e->WaitCompletion();
            auto snap = e->Snapshot();
            if (snap.state == DownloadState::Failed) counters->RecordError(snap.stateText);
        }

        std::string firstError;
        {
            std::lock_guard lock(counters->errMu);
            firstError = counters->firstError;
        }
        std::string status = "匹配 " + std::to_string(seen.size()) + "，新增 " + std::to_string(counters->completed.load()) +
                             "，失败 " + std::to_string(counters->failed.load()) + "，已有但未登记 " + std::to_string(counters->existing.load());
        if (capped) status += "；搜索达到 50 页上限，可能漏检";
        if (missingDates > 0) status += "；跳过 " + std::to_string(missingDates) + " 条发布时间未知的结果";
        if (!firstError.empty()) status += "；" + firstError;
        update(status, counters->failed.load() > 0 ? RetryAt(rule, IsRateLimitedMsg(firstError)) : (UnixNowSeconds() + rule.EffectiveIntervalSeconds()));
    } catch (const std::exception& ex) {
        if (cancel && cancel->load()) return;
        for (auto& e : queued) {
            if (cancel && cancel->load()) return;
            e->WaitCompletion();
        }
        update(std::string("检查失败：") + ex.what(), RetryAt(rule, IsRateLimitedMsg(ex.what())));
    }
}

} // namespace bili
