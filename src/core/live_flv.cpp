#include "core/live_flv.hpp"

#include <cstring>

namespace bili {

FlvStreamWriter::FlvStreamWriter(SegmentCallback openNextPath, SegmentClosedCallback onClosed, int cutMode, uint32_t cutAmount)
    : openNextPath_(std::move(openNextPath)), onClosed_(std::move(onClosed)), cutMode_(cutMode), cutAmount_(cutAmount) {}

FlvStreamWriter::~FlvStreamWriter() {
    Close();
}

void FlvStreamWriter::RequestSplitOnNextKeyframe() {
    splitRequested_.store(true);
}

bool FlvStreamWriter::IsVideoKeyframe(const uint8_t* p, size_t sz) const {
    if (sz < 2) return false;
    uint8_t frameType = (p[0] >> 4) & 0x0F;
    // Enhanced RTMP or standard FLV: frameType 1 = keyframe
    return (frameType == 1) || ((p[0] & 0x80) != 0 && ((p[0] >> 4) & 0x07) == 1);
}

bool FlvStreamWriter::IsVideoSeqHeader(const uint8_t* p, size_t sz) const {
    if (sz < 2) return false;
    if (p[0] & 0x80) {
        // Enhanced FLV (HEVC/AV1): packetType in low 4 bits, 0 = SequenceStart
        return (p[0] & 0x0F) == 0;
    }
    uint8_t codecId = p[0] & 0x0F;
    return (codecId == 7 || codecId == 12) && p[1] == 0;
}

bool FlvStreamWriter::IsAudioSeqHeader(const uint8_t* p, size_t sz) const {
    if (sz < 2) return false;
    uint8_t soundFormat = (p[0] >> 4) & 0x0F;
    return soundFormat == 10 && p[1] == 0; // AAC sequence header
}

void FlvStreamWriter::OpenNewSegment() {
    CloseCurrentSegment();
    currentPath_ = openNextPath_();
    if (!currentPath_.parent_path().empty()) {
        std::filesystem::create_directories(currentPath_.parent_path());
    }
    out_.open(currentPath_, std::ios::binary | std::ios::trunc);
    currentSegmentBytes_ = 0;
    segmentMediaMs_ = 0;

    uint8_t header[13] = {'F', 'L', 'V', 0x01, headerFlags_, 0, 0, 0, 9, 0, 0, 0, 0};
    out_.write(reinterpret_cast<const char*>(header), sizeof(header));
    currentSegmentBytes_ += sizeof(header);
    totalBytesWritten_ += sizeof(header);

    if (!scriptTag_.empty()) WriteTag(18, 0, scriptTag_.data(), scriptTag_.size());
    if (!videoSeqHeader_.empty()) WriteTag(9, 0, videoSeqHeader_.data(), videoSeqHeader_.size());
    if (!audioSeqHeader_.empty()) WriteTag(8, 0, audioSeqHeader_.data(), audioSeqHeader_.size());
}

void FlvStreamWriter::CloseCurrentSegment() {
    if (!out_.is_open()) return;
    out_.flush();
    out_.close();
    if (onClosed_) onClosed_(currentPath_, currentSegmentBytes_);
    currentPath_.clear();
    currentSegmentBytes_ = 0;
}

void FlvStreamWriter::WriteTag(uint8_t tagType, uint32_t tsMs, const uint8_t* payload, size_t payloadSize) {
    if (!out_.is_open()) return;
    uint32_t sz = static_cast<uint32_t>(payloadSize);
    uint8_t hdr[11];
    hdr[0] = tagType;
    hdr[1] = static_cast<uint8_t>((sz >> 16) & 0xFF);
    hdr[2] = static_cast<uint8_t>((sz >> 8) & 0xFF);
    hdr[3] = static_cast<uint8_t>(sz & 0xFF);
    hdr[4] = static_cast<uint8_t>((tsMs >> 16) & 0xFF);
    hdr[5] = static_cast<uint8_t>((tsMs >> 8) & 0xFF);
    hdr[6] = static_cast<uint8_t>(tsMs & 0xFF);
    hdr[7] = static_cast<uint8_t>((tsMs >> 24) & 0xFF);
    hdr[8] = 0; hdr[9] = 0; hdr[10] = 0;

    uint32_t prevSize = sz + 11;
    uint8_t tail[4] = {
        static_cast<uint8_t>((prevSize >> 24) & 0xFF),
        static_cast<uint8_t>((prevSize >> 16) & 0xFF),
        static_cast<uint8_t>((prevSize >> 8) & 0xFF),
        static_cast<uint8_t>(prevSize & 0xFF),
    };

    out_.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    if (payloadSize > 0) out_.write(reinterpret_cast<const char*>(payload), static_cast<std::streamsize>(payloadSize));
    out_.write(reinterpret_cast<const char*>(tail), sizeof(tail));
    uint64_t written = sizeof(hdr) + payloadSize + sizeof(tail);
    currentSegmentBytes_ += written;
    totalBytesWritten_ += written;
}

bool FlvStreamWriter::Feed(const uint8_t* data, size_t len) {
    if (len == 0) return true;
    buf_.insert(buf_.end(), data, data + len);
    bool ok = ProcessBuffer();
    if (readOffset_ > 0) {
        if (readOffset_ >= buf_.size()) {
            buf_.clear();
            readOffset_ = 0;
        } else if (readOffset_ > 65536) {
            buf_.erase(buf_.begin(), buf_.begin() + static_cast<ptrdiff_t>(readOffset_));
            readOffset_ = 0;
        }
    }
    return ok;
}

bool FlvStreamWriter::ProcessBuffer() {
    if (!headerValidated_) {
        if (buf_.size() - readOffset_ < 13) return true;
        const uint8_t* p = buf_.data() + readOffset_;
        if (p[0] != 'F' || p[1] != 'L' || p[2] != 'V' || p[3] != 0x01) return false;
        uint32_t dataOffset = (static_cast<uint32_t>(p[5]) << 24) | (static_cast<uint32_t>(p[6]) << 16) |
                              (static_cast<uint32_t>(p[7]) << 8) | static_cast<uint32_t>(p[8]);
        if (dataOffset < 9 || dataOffset > 4096) return false;
        if (buf_.size() - readOffset_ < dataOffset + 4) return true;
        headerFlags_ = p[4];
        headerValidated_ = true;
        readOffset_ += dataOffset + 4; // skip header + PreviousTagSize0
    }

    while (buf_.size() - readOffset_ >= 11) {
        const uint8_t* p = buf_.data() + readOffset_;
        uint8_t tagType = p[0] & 0x1F;
        uint32_t dataSize = (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
        if (dataSize > 32 * 1024 * 1024) return false;
        if (buf_.size() - readOffset_ < 11 + dataSize + 4) break;

        uint32_t rawTs = (static_cast<uint32_t>(p[7]) << 24) | (static_cast<uint32_t>(p[4]) << 16) |
                         (static_cast<uint32_t>(p[5]) << 8) | static_cast<uint32_t>(p[6]);
        const uint8_t* payload = p + 11;

        if (tagType == 18) {
            scriptTag_.assign(payload, payload + dataSize);
            if (!out_.is_open()) OpenNewSegment();
            else WriteTag(18, 0, payload, dataSize);
        } else if (tagType == 9 || tagType == 8) {
            bool isSeq = (tagType == 9) ? IsVideoSeqHeader(payload, dataSize) : IsAudioSeqHeader(payload, dataSize);
            if (isSeq) {
                if (tagType == 9) videoSeqHeader_.assign(payload, payload + dataSize);
                else audioSeqHeader_.assign(payload, payload + dataSize);
                if (!out_.is_open()) OpenNewSegment();
                else WriteTag(tagType, 0, payload, dataSize);
            } else {
                if (!out_.is_open()) OpenNewSegment();
                if (!hasBaseTs_) {
                    hasBaseTs_ = true;
                    baseTs_ = rawTs;
                    segmentBaseTs_ = rawTs;
                    lastRawTs_ = rawTs;
                }
                int64_t delta = static_cast<int64_t>(rawTs) - static_cast<int64_t>(lastRawTs_);
                if (delta >= 0 && delta < 30000) {
                    totalMediaMs_ += delta;
                    segmentMediaMs_ += delta;
                }
                lastRawTs_ = rawTs;

                bool needCut = splitRequested_.load();
                if (cutMode_ == 1 && cutAmount_ > 0 && segmentMediaMs_ >= static_cast<int64_t>(cutAmount_) * 60000LL) {
                    needCut = true;
                } else if (cutMode_ == 2 && cutAmount_ > 0 && currentSegmentBytes_ >= static_cast<uint64_t>(cutAmount_) * 1024ULL * 1024ULL) {
                    needCut = true;
                }

                if (needCut && tagType == 9 && IsVideoKeyframe(payload, dataSize)) {
                    splitRequested_.store(false);
                    segmentBaseTs_ = rawTs;
                    OpenNewSegment();
                }

                uint32_t relTs = (rawTs >= segmentBaseTs_) ? (rawTs - segmentBaseTs_) : static_cast<uint32_t>(segmentMediaMs_);
                WriteTag(tagType, relTs, payload, dataSize);
            }
        }
        readOffset_ += 11 + dataSize + 4;
    }
    return true;
}

void FlvStreamWriter::Close() {
    CloseCurrentSegment();
}

} // namespace bili
