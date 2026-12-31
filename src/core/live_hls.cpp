#include "core/live_hls.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <thread>
#include <unordered_set>

namespace bili {

namespace {

constexpr size_t kMaxPlaylistBytes = 4 * 1024 * 1024;
constexpr size_t kMaxInitBytes = 4 * 1024 * 1024;
constexpr size_t kMaxSegmentBytes = 64 * 1024 * 1024;
constexpr size_t kMaxDedupKeys = 2048;

uint32_t ReadBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t ReadBE64(const uint8_t* p) {
    return (static_cast<uint64_t>(ReadBE32(p)) << 32) | static_cast<uint64_t>(ReadBE32(p + 4));
}

void WriteBE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

void WriteBE64(uint8_t* p, uint64_t v) {
    WriteBE32(p, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFF));
    WriteBE32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFF));
}

struct BoxHeader {
    size_t offset = 0;
    size_t headerSize = 0;
    size_t totalSize = 0;
    char type[5]{};
};

bool ReadBoxHeader(const uint8_t* data, size_t start, size_t end, BoxHeader& out) {
    if (start >= end || end - start < 8) return false;
    uint64_t sz = ReadBE32(data + start);
    size_t hdr = 8;
    if (sz == 1) {
        if (end - start < 16) return false;
        sz = ReadBE64(data + start + 8);
        hdr = 16;
    } else if (sz == 0) {
        sz = end - start;
    }
    if (sz < hdr || sz > static_cast<uint64_t>(end - start)) return false;
    out.offset = start;
    out.headerSize = hdr;
    out.totalSize = static_cast<size_t>(sz);
    std::memcpy(out.type, data + start + 4, 4);
    out.type[4] = '\0';
    return true;
}

bool BoxIs(const BoxHeader& b, const char* fourcc) {
    return std::memcmp(b.type, fourcc, 4) == 0;
}

std::string ExtractAttribute(std::string_view line, std::string_view key) {
    std::string needle = std::string(key) + "=";
    size_t pos = 0;
    while (pos < line.size()) {
        size_t found = line.find(needle, pos);
        if (found == std::string_view::npos) return {};
        if (found > 0) {
            char prev = line[found - 1];
            if (prev != ',' && prev != ':' && prev != ' ' && prev != '\t') {
                pos = found + 1;
                continue;
            }
        }
        size_t valStart = found + needle.size();
        if (valStart >= line.size()) return {};
        if (line[valStart] == '"') {
            size_t close = line.find('"', valStart + 1);
            if (close == std::string_view::npos) return std::string(line.substr(valStart + 1));
            return std::string(line.substr(valStart + 1, close - valStart - 1));
        }
        size_t end = line.find(',', valStart);
        if (end == std::string_view::npos) end = line.size();
        return Trim(line.substr(valStart, end - valStart));
    }
    return {};
}

std::string InferCodecFromMaster(std::string_view codecsAttr, std::string_view url) {
    std::string low = ToLowerAscii(codecsAttr);
    if (!low.empty()) {
        if (low.find("av01") != std::string::npos || low.find("av1") != std::string::npos) return "av1";
        if (low.find("hev") != std::string::npos || low.find("hvc") != std::string::npos || low.find("h265") != std::string::npos) return "hevc";
        if (low.find("avc") != std::string::npos || low.find("h264") != std::string::npos) return "avc";
    }
    std::string uLow = ToLowerAscii(url);
    if (uLow.find("av1") != std::string::npos) return "av1";
    if (uLow.find("hevc") != std::string::npos) return "hevc";
    return "avc";
}

int ParseOrderParam(const std::string& url) {
    auto parsed = HttpClient::ParseUrl(url);
    if (!parsed || parsed->query.empty()) return 999;
    std::string_view q = parsed->query;
    if (!q.empty() && q[0] == '?') q.remove_prefix(1);
    for (const auto& part : Split(q, '&', true)) {
        auto eq = part.find('=');
        if (eq == std::string::npos) continue;
        if (EqualsIgnoreCaseAscii(part.substr(0, eq), "order")) {
            try { return std::stoi(part.substr(eq + 1)); } catch (...) {}
        }
    }
    return 999;
}

std::string ResolveHlsUri(const std::string& playlistUrl, const std::string& rawUri) {
    std::string resolved = HttpClient::ResolveRelativeUrl(playlistUrl, rawUri);
    if (rawUri.find('?') == std::string::npos) {
        auto parsed = HttpClient::ParseUrl(playlistUrl);
        if (parsed && !parsed->query.empty() && resolved.find('?') == std::string::npos) {
            resolved += parsed->query;
        }
    }
    return resolved;
}

std::string MakeDedupKey(const std::string& resolvedUrl) {
    auto parsed = HttpClient::ParseUrl(resolvedUrl);
    if (parsed) return ToLowerAscii(parsed->path);
    auto qpos = resolvedUrl.find('?');
    return ToLowerAscii(qpos == std::string::npos ? resolvedUrl : resolvedUrl.substr(0, qpos));
}

bool IsBilibiliCookieHost(const std::string& url) {
    auto parsed = HttpClient::ParseUrl(url);
    if (!parsed) return false;
    std::string host = ToLowerAscii(parsed->host);
    return host == "bilibili.com" || EndsWith(host, ".bilibili.com");
}

bool IsRedirectStatus(int code) {
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

void SleepCancelableMs(int ms, const std::atomic<bool>& stopA, const std::atomic<bool>& stopB) {
    int elapsed = 0;
    while (elapsed < ms) {
        if (stopA.load() || stopB.load()) return;
        int step = std::min(50, ms - elapsed);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        elapsed += step;
    }
}

HttpResponse FetchWithRedirects(
    const std::string& startUrl,
    const HlsRecordConfig& cfg,
    size_t maxBodyBytes,
    bool autoDecompress,
    std::string& effectiveUrl,
    const std::atomic<bool>& stopRequested,
    const std::atomic<bool>& globalStopping) {
    std::string current = startUrl;
    effectiveUrl = current;
    HttpResponse resp;
    for (int hop = 0; hop < 6; ++hop) {
        if (stopRequested.load() || globalStopping.load()) {
            resp.statusCode = 0;
            return resp;
        }
        HttpRequest req;
        req.url = current;
        req.userAgent = cfg.userAgent;
        req.referer = cfg.referer;
        if (!cfg.origin.empty() && IsBilibiliCookieHost(current)) {
            req.extraHeaders.emplace_back("Origin", cfg.origin);
        }
        if (!cfg.cookie.empty() && IsBilibiliCookieHost(current)) {
            req.cookie = cfg.cookie;
        }
        req.followRedirects = false;
        req.autoDecompress = autoDecompress;
        req.maxBodyBytes = maxBodyBytes;
        req.connectTimeoutMs = 10000;
        req.receiveTimeoutMs = 20000;
        resp = HttpClient::Send(req, &stopRequested);
        if (IsRedirectStatus(resp.statusCode) && !resp.location.empty()) {
            current = HttpClient::ResolveRelativeUrl(current, resp.location);
            effectiveUrl = current;
            continue;
        }
        effectiveUrl = current;
        return resp;
    }
    return resp;
}

} // namespace

std::vector<HlsMasterEntry> ParseHlsMasterPlaylist(const std::string& body, const std::string& baseUrl) {
    std::vector<HlsMasterEntry> out;
    auto lines = Split(body, '\n', false);
    bool haveInf = false;
    int pendingQn = 0;
    uint64_t pendingBw = 0;
    std::string pendingCodecs;

    for (auto& raw : lines) {
        std::string line = Trim(raw);
        if (line.empty()) continue;
        if (StartsWith(line, "#EXT-X-STREAM-INF:")) {
            std::string_view attrs = std::string_view(line).substr(std::strlen("#EXT-X-STREAM-INF:"));
            pendingQn = 0;
            pendingBw = 0;
            pendingCodecs = ExtractAttribute(attrs, "CODECS");
            auto qnStr = ExtractAttribute(attrs, "BILI-QN");
            auto bwStr = ExtractAttribute(attrs, "BANDWIDTH");
            if (!qnStr.empty()) {
                try { pendingQn = std::stoi(qnStr); } catch (...) {}
            }
            if (!bwStr.empty()) {
                try { pendingBw = std::stoull(bwStr); } catch (...) {}
            }
            haveInf = true;
            continue;
        }
        if (line[0] == '#') continue;
        if (haveInf) {
            haveInf = false;
            std::string fullUrl = HttpClient::ResolveRelativeUrl(baseUrl, line);
            if (pendingQn > 0 && !fullUrl.empty()) {
                HlsMasterEntry entry;
                entry.codec = InferCodecFromMaster(pendingCodecs, fullUrl);
                entry.qn = pendingQn;
                entry.bandwidth = pendingBw;
                entry.order = ParseOrderParam(fullUrl);
                entry.url = std::move(fullUrl);
                out.push_back(std::move(entry));
            }
        }
    }
    return out;
}

HlsMediaPlaylist ParseHlsMediaPlaylist(const std::string& body, const std::string& playlistUrl) {
    HlsMediaPlaylist pl;
    auto lines = Split(body, '\n', false);
    double pendingDuration = 0.0;
    bool pendingKeyframe = false;
    bool pendingHasKeyframe = false;
    bool pendingDiscontinuity = false;

    for (auto& raw : lines) {
        std::string line = Trim(raw);
        if (line.empty()) continue;
        if (StartsWith(line, "#EXT-X-TARGETDURATION:")) {
            try {
                double v = std::stod(Trim(line.substr(std::strlen("#EXT-X-TARGETDURATION:"))));
                if (std::isfinite(v) && v > 0.1) pl.targetDurationSec = v;
            } catch (...) {}
        } else if (StartsWith(line, "#EXT-X-MEDIA-SEQUENCE:")) {
            try {
                pl.mediaSequence = std::stoull(Trim(line.substr(std::strlen("#EXT-X-MEDIA-SEQUENCE:"))));
            } catch (...) {}
        } else if (StartsWith(line, "#EXT-X-MAP:")) {
            std::string_view attrs = std::string_view(line).substr(std::strlen("#EXT-X-MAP:"));
            std::string uri = ExtractAttribute(attrs, "URI");
            if (!uri.empty()) {
                pl.initUri = ResolveHlsUri(playlistUrl, uri);
                pl.initDedupKey = MakeDedupKey(pl.initUri);
                pl.isFmp4 = true;
            }
        } else if (line == "#EXT-X-DISCONTINUITY") {
            pendingDiscontinuity = true;
        } else if (line == "#EXT-X-ENDLIST") {
            pl.endList = true;
        } else if (StartsWith(line, "#EXT-BILI-AUX:")) {
            auto parts = Split(line.substr(std::strlen("#EXT-BILI-AUX:")), '|', false);
            if (parts.size() >= 2) {
                pendingHasKeyframe = true;
                pendingKeyframe = (Trim(parts[1]) == "K");
            }
        } else if (StartsWith(line, "#EXTINF:")) {
            std::string rest = line.substr(std::strlen("#EXTINF:"));
            auto comma = rest.find(',');
            if (comma != std::string::npos) rest = rest.substr(0, comma);
            try {
                double d = std::stod(Trim(rest));
                if (std::isfinite(d) && d >= 0.0) pendingDuration = d;
            } catch (...) {}
        } else if (line[0] == '#') {
            continue;
        } else {
            HlsMediaSegment seg;
            seg.uri = ResolveHlsUri(playlistUrl, line);
            seg.dedupKey = MakeDedupKey(seg.uri);
            seg.durationSec = pendingDuration;
            seg.isKeyframe = pendingKeyframe;
            seg.hasKeyframeInfo = pendingHasKeyframe;
            seg.discontinuity = pendingDiscontinuity;
            pl.segments.push_back(std::move(seg));

            pendingDuration = 0.0;
            pendingKeyframe = false;
            pendingHasKeyframe = false;
            pendingDiscontinuity = false;
        }
    }

    if (!pl.isFmp4) {
        for (const auto& s : pl.segments) {
            if (EndsWith(s.dedupKey, ".m4s") || EndsWith(s.dedupKey, ".mp4")) {
                pl.isFmp4 = true;
                break;
            }
        }
    }
    return pl;
}

bool IsValidFmp4Init(const uint8_t* data, size_t size) {
    if (!data || size < 16) return false;
    BoxHeader first;
    if (!ReadBoxHeader(data, 0, size, first)) return false;
    return BoxIs(first, "ftyp") || BoxIs(first, "moov");
}

void Fmp4Rebaser::LoadInitSegment(const uint8_t* data, size_t size) {
    trackTimescales_.clear();
    Reset();
    if (!data || size < 8) return;

    size_t off = 0;
    BoxHeader top;
    while (ReadBoxHeader(data, off, size, top)) {
        if (BoxIs(top, "moov")) {
            size_t moovEnd = top.offset + top.totalSize;
            size_t moovPos = top.offset + top.headerSize;
            BoxHeader trak;
            while (ReadBoxHeader(data, moovPos, moovEnd, trak)) {
                if (BoxIs(trak, "trak")) {
                    uint32_t trackId = 0;
                    uint32_t timescale = 0;
                    size_t trakEnd = trak.offset + trak.totalSize;
                    size_t trakPos = trak.offset + trak.headerSize;
                    BoxHeader child;
                    while (ReadBoxHeader(data, trakPos, trakEnd, child)) {
                        const uint8_t* p = data + child.offset + child.headerSize;
                        size_t pSize = child.totalSize - child.headerSize;
                        if (BoxIs(child, "tkhd") && pSize >= 16) {
                            uint8_t ver = p[0];
                            if (ver == 0 && pSize >= 16) trackId = ReadBE32(p + 12);
                            else if (ver == 1 && pSize >= 24) trackId = ReadBE32(p + 20);
                        } else if (BoxIs(child, "mdia")) {
                            size_t mdiaEnd = child.offset + child.totalSize;
                            size_t mdiaPos = child.offset + child.headerSize;
                            BoxHeader mchild;
                            while (ReadBoxHeader(data, mdiaPos, mdiaEnd, mchild)) {
                                if (BoxIs(mchild, "mdhd")) {
                                    const uint8_t* mp = data + mchild.offset + mchild.headerSize;
                                    size_t mpSize = mchild.totalSize - mchild.headerSize;
                                    if (mpSize >= 16) {
                                        uint8_t ver = mp[0];
                                        if (ver == 0 && mpSize >= 16) timescale = ReadBE32(mp + 12);
                                        else if (ver == 1 && mpSize >= 24) timescale = ReadBE32(mp + 20);
                                    }
                                }
                                mdiaPos += mchild.totalSize;
                            }
                        }
                        trakPos += child.totalSize;
                    }
                    if (trackId > 0 && timescale > 0) {
                        trackTimescales_[trackId] = timescale;
                    }
                }
                moovPos += trak.totalSize;
            }
        }
        off += top.totalSize;
    }
}

void Fmp4Rebaser::Reset() {
    trackOffsets_.clear();
    hasBaseTime_ = false;
    baseSec_ = 0.0;
    nextSeqNum_ = 1;
}

std::vector<uint8_t> Fmp4Rebaser::ProcessSegment(const uint8_t* data, size_t size) {
    std::vector<uint8_t> out;
    if (!data || size == 0) return out;
    out.reserve(size);

    size_t off = 0;
    BoxHeader top;
    bool parsedAny = false;
    while (ReadBoxHeader(data, off, size, top)) {
        parsedAny = true;
        if (!BoxIs(top, "sidx")) {
            out.insert(out.end(), data + top.offset, data + top.offset + top.totalSize);
        }
        off += top.totalSize;
    }
    if (!parsedAny) {
        out.assign(data, data + size);
        return out;
    }
    if (off < size) {
        out.insert(out.end(), data + off, data + size);
    }

    auto readTfdt = [](const uint8_t* p, size_t pSize, uint8_t& version, uint64_t& value) -> bool {
        if (pSize < 8) return false;
        version = p[0];
        if (version == 0) {
            value = ReadBE32(p + 4);
            return true;
        }
        if (version == 1 && pSize >= 12) {
            value = ReadBE64(p + 4);
            return true;
        }
        return false;
    };

    if (!hasBaseTime_) {
        std::map<uint32_t, uint64_t> minRawByTrack;
        size_t pos = 0;
        BoxHeader moof;
        while (ReadBoxHeader(out.data(), pos, out.size(), moof)) {
            if (BoxIs(moof, "moof")) {
                size_t moofEnd = moof.offset + moof.totalSize;
                size_t mp = moof.offset + moof.headerSize;
                BoxHeader child;
                while (ReadBoxHeader(out.data(), mp, moofEnd, child)) {
                    if (BoxIs(child, "traf")) {
                        uint32_t trackId = 0;
                        bool hasTfdt = false;
                        uint64_t rawTime = 0;
                        size_t trafEnd = child.offset + child.totalSize;
                        size_t tp = child.offset + child.headerSize;
                        BoxHeader tc;
                        while (ReadBoxHeader(out.data(), tp, trafEnd, tc)) {
                            const uint8_t* tcp = out.data() + tc.offset + tc.headerSize;
                            size_t tcSize = tc.totalSize - tc.headerSize;
                            if (BoxIs(tc, "tfhd") && tcSize >= 8) {
                                trackId = ReadBE32(tcp + 4);
                            } else if (BoxIs(tc, "tfdt")) {
                                uint8_t ver = 0;
                                if (readTfdt(tcp, tcSize, ver, rawTime)) hasTfdt = true;
                            }
                            tp += tc.totalSize;
                        }
                        if (trackId > 0 && hasTfdt) {
                            auto it = minRawByTrack.find(trackId);
                            if (it == minRawByTrack.end() || rawTime < it->second) {
                                minRawByTrack[trackId] = rawTime;
                            }
                        }
                    }
                    mp += child.totalSize;
                }
            }
            pos += moof.totalSize;
        }

        if (!minRawByTrack.empty()) {
            double minSec = std::numeric_limits<double>::infinity();
            for (const auto& [tid, raw] : minRawByTrack) {
                auto tsIt = trackTimescales_.find(tid);
                if (tsIt != trackTimescales_.end() && tsIt->second > 0) {
                    double sec = static_cast<double>(raw) / static_cast<double>(tsIt->second);
                    if (sec < minSec) minSec = sec;
                }
            }
            bool haveCommonBase = std::isfinite(minSec);
            if (haveCommonBase) baseSec_ = minSec;
            for (const auto& [tid, raw] : minRawByTrack) {
                auto tsIt = trackTimescales_.find(tid);
                if (haveCommonBase && tsIt != trackTimescales_.end() && tsIt->second > 0) {
                    uint64_t scaled = static_cast<uint64_t>(std::floor(minSec * static_cast<double>(tsIt->second)));
                    trackOffsets_[tid] = std::min(raw, scaled);
                } else {
                    trackOffsets_[tid] = raw;
                }
            }
            hasBaseTime_ = true;
        }
    }

    size_t pos = 0;
    BoxHeader moof;
    while (ReadBoxHeader(out.data(), pos, out.size(), moof)) {
        if (BoxIs(moof, "moof")) {
            size_t moofEnd = moof.offset + moof.totalSize;
            size_t mp = moof.offset + moof.headerSize;
            BoxHeader child;
            while (ReadBoxHeader(out.data(), mp, moofEnd, child)) {
                if (BoxIs(child, "mfhd")) {
                    size_t pSize = child.totalSize - child.headerSize;
                    if (pSize >= 8) {
                        WriteBE32(out.data() + child.offset + child.headerSize + 4, nextSeqNum_++);
                    }
                } else if (BoxIs(child, "traf")) {
                    uint32_t trackId = 0;
                    size_t tfdtPayloadOff = 0;
                    size_t tfdtPayloadSize = 0;
                    size_t trafEnd = child.offset + child.totalSize;
                    size_t tp = child.offset + child.headerSize;
                    BoxHeader tc;
                    while (ReadBoxHeader(out.data(), tp, trafEnd, tc)) {
                        const uint8_t* tcp = out.data() + tc.offset + tc.headerSize;
                        size_t tcSize = tc.totalSize - tc.headerSize;
                        if (BoxIs(tc, "tfhd") && tcSize >= 8) {
                            trackId = ReadBE32(tcp + 4);
                        } else if (BoxIs(tc, "tfdt")) {
                            tfdtPayloadOff = tc.offset + tc.headerSize;
                            tfdtPayloadSize = tcSize;
                        }
                        tp += tc.totalSize;
                    }
                    if (trackId > 0 && tfdtPayloadSize >= 8) {
                        uint8_t ver = 0;
                        uint64_t rawTime = 0;
                        uint8_t* tfdtPtr = out.data() + tfdtPayloadOff;
                        if (readTfdt(tfdtPtr, tfdtPayloadSize, ver, rawTime)) {
                            auto offIt = trackOffsets_.find(trackId);
                            uint64_t offsetTicks = 0;
                            if (offIt != trackOffsets_.end()) {
                                offsetTicks = offIt->second;
                            } else {
                                auto tsIt = trackTimescales_.find(trackId);
                                if (hasBaseTime_ && tsIt != trackTimescales_.end() && tsIt->second > 0) {
                                    offsetTicks = std::min(rawTime, static_cast<uint64_t>(std::floor(baseSec_ * static_cast<double>(tsIt->second))));
                                } else {
                                    offsetTicks = rawTime;
                                }
                                trackOffsets_[trackId] = offsetTicks;
                            }
                            uint64_t rebased = (rawTime >= offsetTicks) ? (rawTime - offsetTicks) : 0;
                            if (ver == 0) {
                                WriteBE32(tfdtPtr + 4, static_cast<uint32_t>(std::min<uint64_t>(rebased, 0xFFFFFFFFULL)));
                            } else if (ver == 1 && tfdtPayloadSize >= 12) {
                                WriteBE64(tfdtPtr + 4, rebased);
                            }
                        }
                    }
                }
                mp += child.totalSize;
            }
        }
        pos += moof.totalSize;
    }

    return out;
}

HlsStreamRecorder::HlsStreamRecorder(HlsRecordConfig config,
                                     OpenSegmentFn openNext,
                                     ClosedSegmentFn onClosed,
                                     OnValidStreamFn onValidStream,
                                     OnProgressFn onProgress)
    : config_(std::move(config)),
      openNext_(std::move(openNext)),
      onClosed_(std::move(onClosed)),
      onValidStream_(std::move(onValidStream)),
      onProgress_(std::move(onProgress)) {}

void HlsStreamRecorder::RequestSplitOnNextKeyframe() {
    splitRequested_.store(true);
}

bool HlsStreamRecorder::Run(const std::atomic<bool>& stopRequested, const std::atomic<bool>& globalStopping) {
    if (config_.url.empty() || !openNext_) return false;

    std::string effectivePlaylistUrl = config_.url;
    HttpResponse initPlResp;
    try {
        initPlResp = FetchWithRedirects(config_.url, config_, kMaxPlaylistBytes, true,
                                        effectivePlaylistUrl, stopRequested, globalStopping);
    } catch (...) {
        return false;
    }
    if (initPlResp.statusCode != 200 || initPlResp.body.empty()) return false;

    HlsMediaPlaylist pl = ParseHlsMediaPlaylist(initPlResp.body, effectivePlaylistUrl);
    if (pl.segments.empty()) return false;

    std::vector<uint8_t> currentInitBytes;
    std::string currentInitKey;
    Fmp4Rebaser rebaser;
    if (pl.isFmp4) {
        if (pl.initUri.empty()) return false;
        std::string initEff;
        HttpResponse initResp;
        try {
            initResp = FetchWithRedirects(pl.initUri, config_, kMaxInitBytes, false,
                                          initEff, stopRequested, globalStopping);
        } catch (...) {
            return false;
        }
        if (initResp.statusCode != 200 ||
            !IsValidFmp4Init(reinterpret_cast<const uint8_t*>(initResp.body.data()), initResp.body.size())) {
            return false;
        }
        currentInitBytes.assign(reinterpret_cast<const uint8_t*>(initResp.body.data()),
                                reinterpret_cast<const uint8_t*>(initResp.body.data()) + initResp.body.size());
        currentInitKey = pl.initDedupKey;
        rebaser.LoadInitSegment(currentInitBytes.data(), currentInitBytes.size());
    }

    std::unordered_set<std::string> seenSet;
    std::deque<std::string> seenOrder;
    auto markSeen = [&](const std::string& key) {
        if (seenSet.insert(key).second) {
            seenOrder.push_back(key);
            while (seenOrder.size() > kMaxDedupKeys) {
                seenSet.erase(seenOrder.front());
                seenOrder.pop_front();
            }
        }
    };

    // Start from first keyframe segment if the playlist provides keyframe hints.
    size_t startIdx = 0;
    for (size_t i = 0; i < pl.segments.size(); ++i) {
        if (pl.segments[i].hasKeyframeInfo && pl.segments[i].isKeyframe) {
            startIdx = i;
            break;
        }
    }
    for (size_t i = 0; i < startIdx; ++i) {
        markSeen(pl.segments[i].dedupKey);
    }

    std::ofstream out;
    std::filesystem::path currentPath;
    uint64_t currentSegmentBytes = 0;
    double segmentMediaSec = 0.0;
    double totalMediaSec = 0.0;
    bool anyValidWritten = false;
    bool validCallbackFired = false;

    auto closeCurrent = [&]() {
        if (!out.is_open()) return;
        out.flush();
        out.close();
        if (onClosed_) onClosed_(currentPath, currentSegmentBytes);
        currentPath.clear();
        currentSegmentBytes = 0;
        segmentMediaSec = 0.0;
    };

    auto openCurrent = [&](bool isFmp4) -> bool {
        closeCurrent();
        currentPath = openNext_(isFmp4 ? ".mp4" : ".ts");
        if (!currentPath.parent_path().empty()) {
            std::filesystem::create_directories(currentPath.parent_path());
        }
        out.open(currentPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        currentSegmentBytes = 0;
        segmentMediaSec = 0.0;
        splitRequested_.store(false);
        rebaser.Reset();
        if (isFmp4 && !currentInitBytes.empty()) {
            out.write(reinterpret_cast<const char*>(currentInitBytes.data()),
                      static_cast<std::streamsize>(currentInitBytes.size()));
            if (!out.good()) return false;
            currentSegmentBytes += currentInitBytes.size();
        }
        return true;
    };

    auto lastNewSegTime = std::chrono::steady_clock::now();
    int consecutivePollErrors = 0;
    bool abortStream = false;

    while (!stopRequested.load() && !globalStopping.load() && !abortStream) {
        auto pollStart = std::chrono::steady_clock::now();

        bool initChanged = false;
        if (pl.isFmp4 && !pl.initUri.empty() && pl.initDedupKey != currentInitKey) {
            std::string initEff;
            try {
                auto initResp = FetchWithRedirects(pl.initUri, config_, kMaxInitBytes, false,
                                                   initEff, stopRequested, globalStopping);
                if (initResp.statusCode == 200 &&
                    IsValidFmp4Init(reinterpret_cast<const uint8_t*>(initResp.body.data()), initResp.body.size())) {
                    currentInitBytes.assign(reinterpret_cast<const uint8_t*>(initResp.body.data()),
                                            reinterpret_cast<const uint8_t*>(initResp.body.data()) + initResp.body.size());
                    currentInitKey = pl.initDedupKey;
                    rebaser.LoadInitSegment(currentInitBytes.data(), currentInitBytes.size());
                    initChanged = true;
                }
            } catch (...) {}
        }

        bool fetchedAnyNew = false;
        for (const auto& seg : pl.segments) {
            if (stopRequested.load() || globalStopping.load()) break;
            if (seenSet.contains(seg.dedupKey)) continue;

            HttpResponse segResp;
            bool segOk = false;
            for (int attempt = 0; attempt < 2; ++attempt) {
                if (stopRequested.load() || globalStopping.load()) break;
                try {
                    std::string segEff;
                    segResp = FetchWithRedirects(seg.uri, config_, kMaxSegmentBytes, false,
                                                 segEff, stopRequested, globalStopping);
                    if (segResp.statusCode == 200 && !segResp.body.empty()) {
                        segOk = true;
                        break;
                    }
                    if (segResp.statusCode == 404 || segResp.statusCode == 410) {
                        // Sliding-window segment expired; skip cleanly.
                        break;
                    }
                    if (segResp.statusCode == 403) {
                        abortStream = true;
                        break;
                    }
                } catch (...) {
                    if (stopRequested.load() || globalStopping.load()) break;
                }
                if (attempt == 0) SleepCancelableMs(250, stopRequested, globalStopping);
            }

            markSeen(seg.dedupKey);
            if (!segOk) {
                if (segResp.statusCode == 404 || segResp.statusCode == 410) continue;
                abortStream = true;
                break;
            }

            bool wantCut = splitRequested_.load();
            if (config_.cutMode == 1 && config_.cutAmount > 0 &&
                segmentMediaSec >= static_cast<double>(config_.cutAmount) * 60.0) {
                wantCut = true;
            } else if (config_.cutMode == 2 && config_.cutAmount > 0 &&
                       currentSegmentBytes >= static_cast<uint64_t>(config_.cutAmount) * 1024ULL * 1024ULL) {
                wantCut = true;
            }

            bool needNewFile = !out.is_open() || initChanged ||
                               (!config_.rawMode && seg.discontinuity) ||
                               (!config_.rawMode && wantCut && (!seg.hasKeyframeInfo || seg.isKeyframe));
            if (needNewFile) {
                initChanged = false;
                if (!openCurrent(pl.isFmp4)) {
                    abortStream = true;
                    break;
                }
            }

            const uint8_t* rawPtr = reinterpret_cast<const uint8_t*>(segResp.body.data());
            size_t rawLen = segResp.body.size();
            std::vector<uint8_t> processed;
            const uint8_t* writePtr = rawPtr;
            size_t writeLen = rawLen;

            if (pl.isFmp4 && !config_.rawMode) {
                processed = rebaser.ProcessSegment(rawPtr, rawLen);
                writePtr = processed.data();
                writeLen = processed.size();
            }

            out.write(reinterpret_cast<const char*>(writePtr), static_cast<std::streamsize>(writeLen));
            if (!out.good()) {
                abortStream = true;
                break;
            }
            out.flush();

            currentSegmentBytes += writeLen;
            double segDur = seg.durationSec > 0.0 ? seg.durationSec : pl.targetDurationSec;
            segmentMediaSec += segDur;
            totalMediaSec += segDur;
            fetchedAnyNew = true;
            lastNewSegTime = std::chrono::steady_clock::now();
            anyValidWritten = true;

            if (!validCallbackFired) {
                validCallbackFired = true;
                if (onValidStream_) onValidStream_(pl.isFmp4);
            }
            if (onProgress_) {
                onProgress_(static_cast<uint64_t>(writeLen), totalMediaSec);
            }
        }

        if (abortStream || pl.endList || stopRequested.load() || globalStopping.load()) break;

        if (!fetchedAnyNew) {
            double idleSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - lastNewSegTime).count();
            if (idleSec >= 30.0) break;
        }

        double targetWaitSec = std::clamp(pl.targetDurationSec * 0.5, 0.35, 1.5);
        double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - pollStart).count();
        int waitMs = static_cast<int>(std::max(0.0, (targetWaitSec - elapsedSec) * 1000.0));
        if (waitMs > 0) SleepCancelableMs(waitMs, stopRequested, globalStopping);
        if (stopRequested.load() || globalStopping.load()) break;

        try {
            std::string nextEff = effectivePlaylistUrl;
            auto plResp = FetchWithRedirects(effectivePlaylistUrl, config_, kMaxPlaylistBytes, true,
                                             nextEff, stopRequested, globalStopping);
            if (plResp.statusCode == 200 && !plResp.body.empty()) {
                effectivePlaylistUrl = nextEff;
                pl = ParseHlsMediaPlaylist(plResp.body, effectivePlaylistUrl);
                consecutivePollErrors = 0;
            } else if (plResp.statusCode == 403 || plResp.statusCode == 404 || plResp.statusCode == 410) {
                ++consecutivePollErrors;
                if (consecutivePollErrors >= 5) break;
                SleepCancelableMs(500, stopRequested, globalStopping);
            } else {
                ++consecutivePollErrors;
                if (consecutivePollErrors >= 10) break;
                SleepCancelableMs(500, stopRequested, globalStopping);
            }
        } catch (...) {
            if (stopRequested.load() || globalStopping.load()) break;
            ++consecutivePollErrors;
            if (consecutivePollErrors >= 10) break;
            SleepCancelableMs(500, stopRequested, globalStopping);
        }
    }

    closeCurrent();
    return anyValidWritten;
}

} // namespace bili
