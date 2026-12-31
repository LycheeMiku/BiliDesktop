#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace bili {

struct HlsMasterEntry {
    std::string codec; // "avc", "hevc", "av1"
    int qn = 0;
    uint64_t bandwidth = 0;
    int order = 999;
    std::string url;
};

struct HlsMediaSegment {
    std::string uri;
    std::string dedupKey;
    double durationSec = 0.0;
    bool isKeyframe = false;
    bool hasKeyframeInfo = false;
    bool discontinuity = false;
};

struct HlsMediaPlaylist {
    double targetDurationSec = 2.0;
    uint64_t mediaSequence = 0;
    std::string initUri;
    std::string initDedupKey;
    bool isFmp4 = false;
    bool endList = false;
    std::vector<HlsMediaSegment> segments;
};

std::vector<HlsMasterEntry> ParseHlsMasterPlaylist(const std::string& body, const std::string& baseUrl);
HlsMediaPlaylist ParseHlsMediaPlaylist(const std::string& body, const std::string& playlistUrl);
bool IsValidFmp4Init(const uint8_t* data, size_t size);

// In-place ISO BMFF fMP4 timestamp rebaser & sequence-number normalizer.
// Strips top-level sidx boxes and patches tfdt / mfhd strictly in-place so trun data_offset remains valid.
class Fmp4Rebaser {
public:
    void LoadInitSegment(const uint8_t* data, size_t size);
    void Reset();
    std::vector<uint8_t> ProcessSegment(const uint8_t* data, size_t size);

private:
    std::map<uint32_t, uint32_t> trackTimescales_;
    std::map<uint32_t, uint64_t> trackOffsets_;
    bool hasBaseTime_ = false;
    double baseSec_ = 0.0;
    uint32_t nextSeqNum_ = 1;
};

struct HlsRecordConfig {
    std::string url;
    std::string userAgent;
    std::string referer = "https://live.bilibili.com/";
    std::string origin = "https://live.bilibili.com";
    std::string cookie;
    bool rawMode = false;
    int cutMode = 0; // 0=Disabled, 1=ByTime(min), 2=BySize(MB)
    uint32_t cutAmount = 100;
    bool expectFmp4 = true;
};

class HlsStreamRecorder {
public:
    using OpenSegmentFn = std::function<std::filesystem::path(const std::string& extension)>;
    using ClosedSegmentFn = std::function<void(const std::filesystem::path&, uint64_t bytes)>;
    using OnValidStreamFn = std::function<void(bool isFmp4)>;
    using OnProgressFn = std::function<void(uint64_t bytesDelta, double totalMediaSeconds)>;

    HlsStreamRecorder(HlsRecordConfig config,
                      OpenSegmentFn openNext,
                      ClosedSegmentFn onClosed,
                      OnValidStreamFn onValidStream = nullptr,
                      OnProgressFn onProgress = nullptr);

    void RequestSplitOnNextKeyframe();

    // Returns true if valid media data was recorded; false if playlist/init/first media failed.
    bool Run(const std::atomic<bool>& stopRequested, const std::atomic<bool>& globalStopping);

private:
    HlsRecordConfig config_;
    OpenSegmentFn openNext_;
    ClosedSegmentFn onClosed_;
    OnValidStreamFn onValidStream_;
    OnProgressFn onProgress_;
    std::atomic<bool> splitRequested_{false};
};

} // namespace bili
