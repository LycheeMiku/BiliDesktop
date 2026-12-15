#include "core/batch_engine.hpp"
#include "core/backup_store.hpp"
#include "core/localizer.hpp"
#include "core/media_download.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace bili {

namespace {

void SleepCancelable(int ms, const std::atomic<bool>* cancel) {
    int elapsed = 0;
    while (elapsed < ms) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        int step = std::min(50, ms - elapsed);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        elapsed += step;
    }
}

} // namespace

std::string BatchEngine::ResolveOutputPath(
    const std::filesystem::path& directory,
    const VideoInfo& video,
    const VideoPage& page,
    int pageNumber,
    bool audioOnly,
    BatchFormat format,
    const AudioStream* selectedAudio,
    const std::optional<std::string>& collectionItemTitle,
    bool& alreadyExists) {
    bool useMkv = BatchPolicy::ChooseMatroska(format, selectedAudio);
    if (audioOnly) {
        auto folder = DownloadNaming::Folder(directory, video);
        std::filesystem::create_directories(folder);
        std::string base = DownloadNaming::AudioBaseName(video, &page, collectionItemTitle);
        auto m4a = folder / PathFromUtf8(base + ".m4a");
        auto mkv = folder / PathFromUtf8(base + ".mkv");
        alreadyExists = BatchPolicy::OutputAlreadyExists(format, m4a, mkv);
        return PathToUtf8(useMkv ? mkv : m4a);
    }
    auto mp4 = directory / PathFromUtf8(BatchPolicy::FileName(video.bvid, pageNumber, page.label, false, false));
    auto mkv = directory / PathFromUtf8(BatchPolicy::FileName(video.bvid, pageNumber, page.label, false, true));
    alreadyExists = BatchPolicy::OutputAlreadyExists(format, mp4, mkv);
    return PathToUtf8(useMkv ? mkv : mp4);
}

void BatchEngine::RunBatch(
    BiliApi& api,
    DownloadQueue& queue,
    std::vector<BatchJobItem>& jobs,
    const std::filesystem::path& directory,
    int modeIndex,
    BatchFormat format,
    const AudioMetadataOptions& audioOpts,
    const std::optional<FavoriteTarget>& favoriteTarget,
    const std::function<void(size_t, const std::string&)>& onItemStatus,
    const std::function<void(const std::string&)>& onSummary,
    const std::atomic<bool>* stopFlag,
    BackupStore* backupStore) {
    bool wantVideo = (modeIndex != 2);
    bool wantAudio = (modeIndex != 1);
    bool audioOnly = (modeIndex == 2);
    int64_t session = api.SessionVersion();
    std::string ua = api.UserAgent();

    struct QueuedItem {
        size_t jobIndex = 0;
        std::shared_ptr<DownloadEntry> entry;
    };
    std::vector<QueuedItem> queuedItems;
    queuedItems.reserve(jobs.size());

    int stoppedBeforeEnqueue = 0;

    for (size_t idx = 0; idx < jobs.size(); ++idx) {
        if (!jobs[idx].selected) continue;
        if (stopFlag && stopFlag->load()) {
            if (onItemStatus) onItemStatus(idx, "已停止");
            ++stoppedBeforeEnqueue;
            continue;
        }

        if (onItemStatus) onItemStatus(idx, "排队中");
        BatchJobItem job = jobs[idx];
        std::string initialTitle = job.label.empty() ? job.bvid : job.label;
        if (job.video && job.page) {
            initialTitle = job.video->pages.size() > 1 ? (job.video->title + " · " + job.page->label) : job.video->title;
        }

        auto entry = queue.Enqueue(initialTitle, PathToUtf8(directory),
            [&api, job, directory, wantVideo, wantAudio, audioOnly, format, audioOpts, session, ua, favoriteTarget, backupStore, idx, onItemStatus](TransferControl& ctrl, const std::function<void(const std::string&)>& report) -> std::string {
                std::string lastOutPath;
                MediaDownload::InSlot([&] {
                    ctrl.WaitIfPaused();
                    if (api.SessionVersion() != session) throw std::runtime_error("登录会话已变化，请重新查询。");

                    VideoInfo video;
                    std::vector<VideoPage> pagesToRun;
                    std::vector<int> pageNums;
                    if (job.video && job.page) {
                        video = *job.video;
                        pagesToRun.push_back(*job.page);
                        pageNums.push_back(job.pageNumber > 0 ? job.pageNumber : 1);
                    } else {
                        if (report) report("正在读取视频信息…");
                        if (onItemStatus) onItemStatus(idx, "正在读取视频信息…");
                        video = api.GetVideo(job.bvid, &ctrl.CancelFlag());
                        if (job.collectionTitle) video.collectionTitle = job.collectionTitle;
                        if (job.collectionNumber) video.collectionNumber = job.collectionNumber;
                        if (video.pages.empty()) throw std::runtime_error("视频没有可访问的分 P。");
                        for (size_t p = 0; p < video.pages.size(); ++p) {
                            pagesToRun.push_back(video.pages[p]);
                            pageNums.push_back(static_cast<int>(p) + 1);
                        }
                    }

                    size_t totalParts = pagesToRun.size();
                    int partDone = 0;
                    int partSkipped = 0;
                    std::string firstErr;
                    std::optional<std::string> colItemTitle = job.label;

                    for (size_t p = 0; p < totalParts; ++p) {
                        ctrl.WaitIfPaused();
                        if (api.SessionVersion() != session) throw std::runtime_error("登录会话已变化，请重新查询。");
                        const auto& page = pagesToRun[p];
                        int pageNum = pageNums[p];

                        // Fast path: check output file existence before calling playurl when not audio-only
                        if (!audioOnly) {
                            auto mp4 = directory / PathFromUtf8(BatchPolicy::FileName(video.bvid, pageNum, page.label, false, false));
                            auto mkv = directory / PathFromUtf8(BatchPolicy::FileName(video.bvid, pageNum, page.label, false, true));
                            if (BatchPolicy::OutputAlreadyExists(format, mp4, mkv)) {
                                ++partSkipped;
                                continue;
                            }
                        }

                        try {
                            bool partDoneOk = false;
                            for (int streamAttempt = 0; streamAttempt < 2 && !partDoneOk; ++streamAttempt) {
                                ctrl.WaitIfPaused();
                                if (api.SessionVersion() != session) throw std::runtime_error("登录会话已变化，请重新查询。");
                                std::string fetchMsg = streamAttempt == 0 ? "正在获取视频下载地址…" : "正在刷新下载地址并重试…";
                                if (report) report(fetchMsg);
                                if (onItemStatus) onItemStatus(idx, totalParts > 1 ? (std::to_string(p + 1) + "/" + std::to_string(totalParts) + " · " + fetchMsg) : fetchMsg);

                                auto streams = api.GetStreamsForPage(video.bvid, page, &ctrl.CancelFlag());
                                if (streams.isPreview) throw std::runtime_error("当前账号只能获取预览，未作为完整视频下载。");
                                std::optional<VideoStream> v = wantVideo ? BatchPolicy::ChooseVideo(streams.video) : std::nullopt;
                                std::optional<AudioStream> a = wantAudio ? BatchPolicy::ChooseAudio(streams.audio) : std::nullopt;
                                if (wantVideo && !v) throw std::runtime_error("没有可用视频流。");
                                // Allow silent videos when downloading Audio+Video; require audio only in AudioOnly mode.
                                if (audioOnly && !a) throw std::runtime_error("没有可用音频流。");

                                bool exists = false;
                                std::string outPath = ResolveOutputPath(directory, video, page, pageNum, audioOnly, format, a ? &*a : nullptr, colItemTitle, exists);
                                std::string displayTitle = totalParts > 1 ? (video.title + " · " + page.label) : video.title;
                                if (ctrl.onIdentity) ctrl.onIdentity(displayTitle, outPath);
                                if (exists) {
                                    ++partSkipped;
                                    partDoneOk = true;
                                    break;
                                }

                                std::optional<AudioMetadata> meta;
                                if (audioOnly) {
                                    meta = audioOpts.ForVideo(video, &page, video.collectionNumber, video.collectionTitle, colItemTitle);
                                }

                                std::optional<std::vector<std::string>> vUrls = v ? std::optional(v->AllUrls()) : std::nullopt;
                                std::optional<std::vector<std::string>> aUrls = a ? std::optional(a->AllUrls()) : std::nullopt;
                                std::vector<LegacySegment> legacy;
                                if (v && !v->legacySegments.empty()) legacy = v->legacySegments;
                                else if (a && !a->legacySegments.empty()) legacy = a->legacySegments;

                                try {
                                    MediaDownload::DownloadWithinSlot(vUrls, aUrls, std::nullopt, PathFromUtf8(outPath), ua, [&](const std::string& msg) {
                                        if (report) report(msg);
                                        if (onItemStatus) onItemStatus(idx, totalParts > 1 ? (std::to_string(p + 1) + "/" + std::to_string(totalParts) + " · " + msg) : msg);
                                    }, VideoProcessing::Copy, &ctrl, meta, legacy);

                                    if (favoriteTarget && backupStore && wantVideo && wantAudio) {
                                        backupStore->RecordFavoriteFile(favoriteTarget->accountId, favoriteTarget->folderId, video.bvid, page.cid, outPath);
                                    }
                                    lastOutPath = outPath;
                                    ++partDone;
                                    partDoneOk = true;
                                } catch (const std::exception& ex) {
                                    if (ctrl.IsCanceled()) throw;
                                    if (std::filesystem::exists(PathFromUtf8(outPath))) {
                                        ++partSkipped;
                                        partDoneOk = true;
                                        break;
                                    }
                                    if (streamAttempt + 1 >= 2 || !MediaDownload::IsRetryableTransferError(ex.what())) {
                                        throw;
                                    }
                                    SleepCancelable(2500, &ctrl.CancelFlag());
                                }
                            }
                        } catch (const std::exception& ex) {
                            if (ctrl.IsCanceled()) throw;
                            if (firstErr.empty()) firstErr = (totalParts > 1 ? ("P" + std::to_string(pageNum) + ": ") : "") + ex.what();
                        }
                    }

                    if (!firstErr.empty()) {
                        if (onItemStatus) onItemStatus(idx, "失败：" + firstErr);
                        throw std::runtime_error(firstErr);
                    }
                    if (partDone == 0 && partSkipped > 0) {
                        ctrl.MarkSkipped();
                        if (onItemStatus) onItemStatus(idx, "已跳过");
                    } else if (totalParts > 1) {
                        if (onItemStatus) onItemStatus(idx, "完成 " + std::to_string(partDone) + "，跳过 " + std::to_string(partSkipped));
                    } else {
                        if (onItemStatus) onItemStatus(idx, "完成");
                    }
                }, &ctrl.CancelFlag(), [&api, session] { return api.SessionVersion() == session; }, &ctrl);
                return lastOutPath;
            });

        queuedItems.push_back({idx, std::move(entry)});
    }

    // Monitor stopFlag ("停止排队"): cancel entries still Waiting without aborting already-running downloads.
    bool stopApplied = false;
    for (;;) {
        if (stopFlag && stopFlag->load() && !stopApplied) {
            stopApplied = true;
            for (auto& qi : queuedItems) {
                if (qi.entry->State() == DownloadState::Waiting) {
                    qi.entry->Cancel();
                    if (onItemStatus) onItemStatus(qi.jobIndex, "已停止");
                }
            }
        }
        bool anyActive = false;
        for (const auto& qi : queuedItems) {
            if (qi.entry->IsActive()) { anyActive = true; break; }
        }
        if (!anyActive) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    int completed = 0;
    int failed = 0;
    int stopped = stoppedBeforeEnqueue;
    for (auto& qi : queuedItems) {
        qi.entry->WaitCompletion();
        auto snap = qi.entry->Snapshot();
        if (snap.state == DownloadState::Completed || snap.state == DownloadState::Skipped) {
            ++completed;
        } else if (snap.state == DownloadState::Canceled) {
            if (onItemStatus) onItemStatus(qi.jobIndex, "已停止");
            ++stopped;
        } else if (snap.state == DownloadState::Failed) {
            if (onItemStatus) onItemStatus(qi.jobIndex, snap.stateText.empty() ? "失败" : snap.stateText);
            ++failed;
        }
    }

    if (onSummary) {
        onSummary(Localizer::Format("完成 {0}，失败 {1}，已停止 {2}", {
            std::to_string(completed),
            std::to_string(failed),
            std::to_string(stopped)
        }));
    }
}

} // namespace bili
