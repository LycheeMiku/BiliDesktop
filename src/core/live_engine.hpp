#pragma once

#include "core/live_danmaku.hpp"
#include "core/live_flv.hpp"
#include "core/live_hls.hpp"
#include "core/live_merge.hpp"
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace bili {

enum class LiveRecordMode { Standard = 0, RawData = 1 };
enum class LiveCuttingMode { Disabled = 0, ByTime = 1, BySize = 2 };
enum class LiveStreamFormat { Flv = 0, HlsFmp4 = 1, HlsTs = 2 };

struct LiveRecordingOptions {
    LiveRecordMode mode = LiveRecordMode::Standard;
    std::string quality = "avc30000,hevc30000,avc25000,hevc25000,avc20000,hevc20000,avc15000,hevc15000,avc10000,hevc10000,avc400,hevc400,avc250,hevc250,avc150,hevc150";
    LiveCuttingMode cut = LiveCuttingMode::Disabled;
    uint32_t cutAmount = 100;
    bool cutOnTitle = false;
    bool danmaku = false;
    bool saveCover = false;
};

struct LiveRoomState {
    std::string id; // UUID
    int roomId = 0;
    int shortId = 0;
    std::string name;
    std::string title;
    std::string coverUrl;
    bool streaming = false;
    bool recording = false;
    bool autoRecord = true;
    std::optional<double> networkMibps;
    std::optional<double> durationRatio;
    int recordingQn = 0;
    std::string recordingCodec;
    std::string recordingFormat;
};

struct LiveStreamChoice {
    std::string codec; // "avc", "hevc", or "av1"
    int qn = 0;
    std::vector<std::string> urls;
    LiveStreamFormat format = LiveStreamFormat::Flv;
    std::vector<int> acceptQn;
    std::string masterUrl;
};

struct LiveStreamCandidate {
    std::string url;
    std::string codec;
    int qn = 0;
    LiveStreamFormat format = LiveStreamFormat::Flv;
};

class LiveEngine {
public:
    LiveEngine(std::string cookie, std::optional<std::filesystem::path> stateDirectory = std::nullopt, int mergeDelaySeconds = 30);
    ~LiveEngine();

    LiveEngine(const LiveEngine&) = delete;
    LiveEngine& operator=(const LiveEngine&) = delete;

    std::string DirectoryPath() const;
    LiveRecordingOptions Options() const;
    std::optional<std::string> LastError() const;

    void UpdateCookie(const std::string& cookie);
    void UpdateUserAgent(const std::string& userAgent);
    void SetDirectory(const std::string& path);
    void SetOptions(const LiveRecordingOptions& options);

    std::vector<LiveRoomState> Rooms() const;
    std::vector<LiveEvent> ReadEvents() const;

    std::string AddRoom(const std::string& input);
    void RemoveRoom(const std::string& id);
    void ToggleAuto(const std::string& id);
    void RefreshRoom(const std::string& id);
    void StartRoom(const std::string& id, const std::function<bool()>& canStart = nullptr);
    void StopRoom(const std::string& id);
    void StopAll();

    // Pure helpers (also unit-tested)
    static int ParseRoomId(const std::string& input);
    static std::string ResolveRoomInput(const std::string& input);
    static std::vector<std::pair<std::string, int>> ParseQualityPriority(const std::string& priority);
    static std::vector<LiveStreamChoice> ParsePlayInfoStreams(const std::string& jsonBody);
    static std::vector<LiveStreamChoice> ParseMasterM3u8Streams(const std::string& m3u8Body, const std::string& baseUrl, LiveStreamFormat format = LiveStreamFormat::HlsFmp4);
    static std::vector<int> PlanTargetQns(const std::vector<LiveStreamChoice>& probeStreams, const std::string& priority);
    static std::vector<LiveStreamCandidate> SelectStreamCandidates(const std::vector<LiveStreamChoice>& available, const std::string& priority, bool allowFallback = true);
    static std::vector<std::string> SelectStreamUrls(const std::vector<LiveStreamChoice>& available, const std::string& priority);
    static std::string FormatQnLabel(int qn);
    static std::string FormatStreamFormatLabel(LiveStreamFormat format);

private:
    struct RoomEntry {
        std::string id;
        int roomId = 0;
        int shortId = 0;
        std::string name;
        std::string title;
        std::string coverUrl;
        bool streaming = false;
        bool autoRecord = true;
        bool autoRecordForThisSession = true;

        std::atomic<bool> recording{false};
        std::atomic<bool> stopRequested{false};
        std::thread recordThread;
        std::unique_ptr<LiveDanmakuClient> danmaku;
        std::function<void()> activeSplitTrigger;
        std::mutex splitMu;

        std::mutex metricsMu;
        std::optional<double> networkMibps;
        int64_t networkTimeMs = 0;
        std::optional<double> durationRatio;
        int64_t ratioTimeMs = 0;
        int recordingQn = 0;
        std::string recordingCodec;
        std::string recordingFormat;
    };

    void SaveSettingsLocked();
    void AppendEvent(const LiveEvent& ev);
    void SetError(const std::string& msg, std::optional<int> roomId = std::nullopt);
    void ClearRoomError(int roomId);
    void RecoverInterruptedSessions();
    void StartRoomInternal(const std::shared_ptr<RoomEntry>& room);
    void RecordWorker(const std::shared_ptr<RoomEntry>& room);
    void FetchRoomInfo(const std::shared_ptr<RoomEntry>& room);
    std::string EffectiveCookie(const std::string& baseCookie);
    std::optional<std::string> GetWbiKey(const std::string& cookie, const std::string& ua);
    std::vector<LiveStreamChoice> QueryPlayInfo(int roomId, int qn, const std::string& cookie, const std::string& ua);
    std::vector<LiveStreamCandidate> FetchStreamCandidates(int roomId);
    std::vector<std::string> FetchStreamUrls(int roomId);
    void ScheduleAutoMerge(const std::string& sessionId, int roomId, const std::shared_ptr<RoomEntry>& room, bool waitForSettle);
    void WatchLoop();
    std::shared_ptr<RoomEntry> FindRoomLocked(const std::string& id) const;

    std::filesystem::path stateDir_;
    std::filesystem::path settingsPath_;
    std::filesystem::path journalPath_;
    HANDLE lockFile_ = INVALID_HANDLE_VALUE;

    mutable std::mutex mu_;
    mutable std::mutex journalMu_;
    std::mutex mergeMu_;
    mutable std::mutex errorMu_;
    std::mutex authMu_;

    std::string directory_;
    std::string cookie_;
    std::string userAgent_;
    std::string guestBuvid_;
    std::string wbiKey_;
    int64_t wbiExpires_ = 0;
    std::string wbiCookieSnapshot_;
    LiveRecordingOptions options_;
    int mergeDelaySeconds_ = 30;
    std::vector<std::shared_ptr<RoomEntry>> rooms_;

    std::optional<std::string> lastError_;
    std::optional<int> lastErrorRoomId_;

    std::atomic<bool> stopping_{false};
    std::thread watcher_;
};

} // namespace bili
