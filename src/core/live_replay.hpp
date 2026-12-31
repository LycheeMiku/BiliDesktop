#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bili {

enum class LiveReplayAuthStatus {
    Ok,
    NotLoggedIn,
    NoPermission,
    ApiError,
};

struct LiveReplayEntry {
    int64_t replayId = 0;
    int roomId = 0;
    int64_t anchorUid = 0;
    std::string liveKey;
    int64_t startTime = 0;
    int64_t endTime = 0;
    int64_t durationSec = 0;
    std::string title;
    std::string cover;
    int replayStatus = 0;
    std::string downloadUrl;
    int alarmCode = 0;
    std::string alarmMessage;
    bool isOwnRoom = false;
};

struct LiveReplayListResult {
    LiveReplayAuthStatus status = LiveReplayAuthStatus::ApiError;
    int apiCode = 0;
    std::string message;
    bool isOwnRoom = false;
    std::vector<LiveReplayEntry> entries;
};

struct LiveReplaySliceStream {
    int64_t startTime = 0;
    int64_t endTime = 0;
    std::string streamUrl;
    int type = 0;
};

struct LiveReplayDownloadInfo {
    int status = 0; // 30 = ready, -30 = synthesis failed, other = synthesizing
    int64_t estimatedTime = 0;
    int64_t currentTime = 0;
    int64_t mergeTime = 0;
    std::string toast;
    std::vector<std::string> urls;
};

struct LiveReplayConfig {
    std::string cookie;
    std::string userAgent;
    std::string apiBaseUrl = "https://api.live.bilibili.com";
    int synthPollIntervalMs = 10000;
    int synthMaxWaitSeconds = 1800;
};

struct LiveReplayDownloadProgress {
    std::string phase; // "slice", "synthesizing", "downloading"
    int downloadedSegments = 0;
    int totalSegments = 0;
    uint64_t downloadedBytes = 0;
    uint64_t totalBytes = 0;
    std::string message;
};

class LiveReplayClient {
public:
    // Pure helpers (also unit-tested)
    static std::string ExtractCookieValue(const std::string& cookie, std::string_view name);
    static LiveReplayListResult ParseReplayListJson(const std::string& jsonBody, bool isOwnRoom, int64_t anchorUid);
    static std::vector<LiveReplaySliceStream> ParseSliceStreamsJson(
        const std::string& jsonBody,
        LiveReplayAuthStatus* outStatus = nullptr,
        std::string* outMessage = nullptr);
    static LiveReplayDownloadInfo ParseAnchorDownloadJson(
        const std::string& jsonBody,
        int* outApiCode = nullptr,
        std::string* outApiMessage = nullptr);
    static std::optional<LiveReplayDownloadInfo> ParseUidRecordStatusJson(
        const std::string& jsonBody,
        int64_t targetRecordId);
    static std::optional<LiveReplayEntry> MatchReplayForSession(
        const std::vector<LiveReplayEntry>& entries,
        int roomId,
        int64_t liveTimeUnix);

    // Network operations
    static LiveReplayListResult ListRoomReplays(
        const LiveReplayConfig& cfg,
        int roomId,
        int64_t anchorUid,
        int timeRange = 3,
        const std::atomic<bool>* cancel = nullptr);

    static std::vector<LiveReplaySliceStream> FetchSliceStreams(
        const LiveReplayConfig& cfg,
        const LiveReplayEntry& entry,
        int64_t startTime,
        int64_t endTime,
        LiveReplayAuthStatus* outStatus = nullptr,
        std::string* outMessage = nullptr,
        const std::atomic<bool>* cancel = nullptr);

    static std::filesystem::path DownloadVodStreamToFile(
        const LiveReplayConfig& cfg,
        const std::string& streamUrl,
        const std::filesystem::path& outputPathWithoutExt,
        const std::function<void(const LiveReplayDownloadProgress&)>& onProgress = nullptr,
        const std::atomic<bool>* cancel = nullptr);

    static std::filesystem::path SynthesizeAndDownloadOwnReplayMp4(
        const LiveReplayConfig& cfg,
        const LiveReplayEntry& entry,
        const std::filesystem::path& destinationMp4,
        const std::function<void(const LiveReplayDownloadProgress&)>& onProgress = nullptr,
        const std::atomic<bool>* cancel = nullptr);

    static std::vector<std::filesystem::path> DownloadReplaySlicesOrMp4(
        const LiveReplayConfig& cfg,
        const LiveReplayEntry& entry,
        int64_t startTime,
        int64_t endTime,
        const std::function<std::filesystem::path(int64_t sliceStartUnix, bool isFullMp4)>& makePathNoExt,
        const std::function<void(const LiveReplayDownloadProgress&)>& onProgress = nullptr,
        const std::atomic<bool>* cancel = nullptr);
};

} // namespace bili
