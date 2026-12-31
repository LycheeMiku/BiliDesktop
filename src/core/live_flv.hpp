#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace bili {

// Real-time FLV tag parser & re-timestamping writer for Standard recording mode.
// Preserves sequence headers so time/size/title splits produce valid standalone FLV files.
class FlvStreamWriter {
public:
    using SegmentCallback = std::function<std::filesystem::path()>; // returns path for next segment
    using SegmentClosedCallback = std::function<void(const std::filesystem::path&, uint64_t bytes)>;

    FlvStreamWriter(SegmentCallback openNextPath, SegmentClosedCallback onClosed,
                    int cutMode /*0=Disabled, 1=ByTime(min), 2=BySize(MB)*/, uint32_t cutAmount);
    ~FlvStreamWriter();

    // Feed raw HTTP-FLV bytes. Returns false if FLV header is invalid.
    bool Feed(const uint8_t* data, size_t len);
    void RequestSplitOnNextKeyframe();
    void Close();

    bool HasValidHeader() const { return headerValidated_; }
    double TotalMediaDurationSeconds() const { return totalMediaMs_ / 1000.0; }
    uint64_t TotalBytesWritten() const { return totalBytesWritten_; }
    std::filesystem::path CurrentPath() const { return currentPath_; }

private:
    bool ProcessBuffer();
    void OpenNewSegment();
    void CloseCurrentSegment();
    void WriteTag(uint8_t tagType, uint32_t tsMs, const uint8_t* payload, size_t payloadSize);
    bool IsVideoKeyframe(const uint8_t* payload, size_t size) const;
    bool IsVideoSeqHeader(const uint8_t* payload, size_t size) const;
    bool IsAudioSeqHeader(const uint8_t* payload, size_t size) const;

    SegmentCallback openNextPath_;
    SegmentClosedCallback onClosed_;
    int cutMode_ = 0;
    uint32_t cutAmount_ = 100;

    std::vector<uint8_t> buf_;
    size_t readOffset_ = 0;
    bool headerValidated_ = false;
    uint8_t headerFlags_ = 0x05;

    std::ofstream out_;
    std::filesystem::path currentPath_;
    uint64_t currentSegmentBytes_ = 0;
    uint64_t totalBytesWritten_ = 0;

    bool hasBaseTs_ = false;
    uint32_t baseTs_ = 0;
    uint32_t segmentBaseTs_ = 0;
    uint32_t lastRawTs_ = 0;
    int64_t totalMediaMs_ = 0;
    int64_t segmentMediaMs_ = 0;

    std::vector<uint8_t> scriptTag_;
    std::vector<uint8_t> videoSeqHeader_;
    std::vector<uint8_t> audioSeqHeader_;
    std::atomic<bool> splitRequested_{false};
};

} // namespace bili
