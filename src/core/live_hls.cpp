#include "core/live_hls.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <mutex>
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

namespace {

bool IsValidSegmentTopBox(const uint8_t* data, size_t size) {
    if (!data || size < 8) return false;
    uint32_t sz = ReadBE32(data);
    if (sz != 0 && sz != 1 && sz < 8) return false;
    const char* t = reinterpret_cast<const char*>(data + 4);
    static const char* kValidTypes[] = {"moof", "sidx", "styp", "ftyp", "free", "prft", "emsg"};
    for (const char* valid : kValidTypes) {
        if (std::memcmp(t, valid, 4) == 0) return true;
    }
    return false;
}

bool ExtractQueryFromUrl(const std::string& url, std::string& outQuery) {
    auto qpos = url.find('?');
    if (qpos == std::string::npos) {
        outQuery.clear();
        return false;
    }
    auto hpos = url.find('#', qpos);
    outQuery = (hpos == std::string::npos) ? url.substr(qpos) : url.substr(qpos, hpos - qpos);
    return !outQuery.empty();
}

bool IsDigitsAscii(std::string_view s) {
    if (s.empty()) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
}

} // namespace

std::string HlsNumericSegmentRef::BuildUrl(uint64_t seq, const std::string& extraParam) const {
    std::string numStr = std::to_string(seq);
    if (!filePrefix.empty() && numStr.size() < digitWidth) {
        numStr.insert(0, digitWidth - numStr.size(), '0');
    }
    std::string url = dirPrefix + filePrefix + numStr + extension + query;
    if (!extraParam.empty()) {
        auto eq = extraParam.find('=');
        if (eq != std::string::npos) {
            url = AppendOrReplaceQueryParam(url, extraParam.substr(0, eq), extraParam.substr(eq + 1));
        } else {
            url += (url.find('?') == std::string::npos ? "?" : "&") + extraParam;
        }
    }
    return url;
}

std::string AppendOrReplaceQueryParam(const std::string& url, const std::string& key, const std::string& value) {
    if (key.empty()) return url;
    std::string fragment;
    std::string base = url;
    auto hpos = base.find('#');
    if (hpos != std::string::npos) {
        fragment = base.substr(hpos);
        base.resize(hpos);
    }
    auto qpos = base.find('?');
    std::string pathPart = (qpos == std::string::npos) ? base : base.substr(0, qpos);
    std::string queryPart = (qpos == std::string::npos) ? "" : base.substr(qpos + 1);

    std::vector<std::string> kept;
    for (const auto& part : Split(queryPart, '&', true)) {
        auto eq = part.find('=');
        std::string k = (eq == std::string::npos) ? part : part.substr(0, eq);
        if (k != key) kept.push_back(part);
    }
    kept.push_back(key + "=" + value);

    std::string out = pathPart + "?";
    for (size_t i = 0; i < kept.size(); ++i) {
        if (i > 0) out.push_back('&');
        out += kept[i];
    }
    out += fragment;
    return out;
}

std::optional<HlsNumericSegmentRef> ParseNumericM4sSegment(const std::string& resolvedUrl) {
    std::string clean = Trim(resolvedUrl);
    if (clean.empty()) return std::nullopt;
    auto hpos = clean.find('#');
    if (hpos != std::string::npos) clean.resize(hpos);

    auto qpos = clean.find('?');
    std::string pathPart = (qpos == std::string::npos) ? clean : clean.substr(0, qpos);
    std::string queryPart = (qpos == std::string::npos) ? "" : clean.substr(qpos);

    auto slash = pathPart.rfind('/');
    if (slash == std::string::npos) return std::nullopt;

    std::string dirPrefix = pathPart.substr(0, slash + 1);
    std::string fileName = pathPart.substr(slash + 1);
    if (fileName.size() <= 4) return std::nullopt;

    std::string ext = fileName.substr(fileName.size() - 4);
    if (!EqualsIgnoreCaseAscii(ext, ".m4s")) return std::nullopt;

    std::string stem = fileName.substr(0, fileName.size() - 4);
    size_t digitStart = stem.size();
    while (digitStart > 0 && stem[digitStart - 1] >= '0' && stem[digitStart - 1] <= '9') {
        --digitStart;
    }
    if (digitStart == stem.size()) return std::nullopt;

    std::string filePrefix = stem.substr(0, digitStart);
    std::string digits = stem.substr(digitStart);
    uint64_t seq = 0;
    try {
        seq = std::stoull(digits);
    } catch (...) {
        return std::nullopt;
    }

    HlsNumericSegmentRef ref;
    ref.dirPrefix = std::move(dirPrefix);
    ref.filePrefix = std::move(filePrefix);
    ref.sequence = seq;
    ref.digitWidth = digits.size();
    ref.extension = std::move(ext);
    ref.query = std::move(queryPart);
    return ref;
}

std::optional<int64_t> ParseInitUnixTimestamp(const std::string& initUri) {
    std::string clean = Trim(initUri);
    auto qpos = clean.find('?');
    if (qpos != std::string::npos) clean.resize(qpos);
    auto slash = clean.rfind('/');
    std::string base = (slash == std::string::npos) ? clean : clean.substr(slash + 1);
    if (base.size() != 15) return std::nullopt; // "h" + 10 digits + ".m4s"
    if (base[0] != 'h' && base[0] != 'H') return std::nullopt;
    if (!EqualsIgnoreCaseAscii(std::string_view(base).substr(11, 4), ".m4s")) return std::nullopt;
    std::string_view digits = std::string_view(base).substr(1, 10);
    if (!IsDigitsAscii(digits)) return std::nullopt;
    try {
        return std::stoll(std::string(digits));
    } catch (...) {
        return std::nullopt;
    }
}

Fmp4InitInfo InspectFmp4Init(const uint8_t* data, size_t size) {
    Fmp4InitInfo info;
    if (!IsValidFmp4Init(data, size)) return info;
    info.valid = true;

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
                    bool isVideo = false;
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
                                const uint8_t* mp = data + mchild.offset + mchild.headerSize;
                                size_t mpSize = mchild.totalSize - mchild.headerSize;
                                if (BoxIs(mchild, "mdhd") && mpSize >= 16) {
                                    uint8_t ver = mp[0];
                                    if (ver == 0 && mpSize >= 16) timescale = ReadBE32(mp + 12);
                                    else if (ver == 1 && mpSize >= 24) timescale = ReadBE32(mp + 20);
                                } else if (BoxIs(mchild, "hdlr") && mpSize >= 12) {
                                    if (std::memcmp(mp + 8, "vide", 4) == 0) isVideo = true;
                                }
                                mdiaPos += mchild.totalSize;
                            }
                        }
                        trakPos += child.totalSize;
                    }
                    if (trackId > 0 && timescale > 0) {
                        info.trackTimescales[trackId] = timescale;
                    }
                    if (isVideo && trackId > 0 && info.videoTrackId == 0) {
                        info.videoTrackId = trackId;
                    }
                }
                moovPos += trak.totalSize;
            }
        }
        off += top.totalSize;
    }

    if (info.videoTrackId == 0 && !info.trackTimescales.empty()) {
        if (info.trackTimescales.contains(1)) info.videoTrackId = 1;
        else info.videoTrackId = info.trackTimescales.begin()->first;
    }
    return info;
}

Fmp4SegmentInfo InspectFmp4Segment(const uint8_t* data, size_t size, uint32_t videoTrackId) {
    Fmp4SegmentInfo info;
    if (!data || size < 8) return info;

    auto readTfdt = [](const uint8_t* p, size_t pSize, uint64_t& value) -> bool {
        if (pSize < 8) return false;
        uint8_t ver = p[0];
        if (ver == 0) {
            value = ReadBE32(p + 4);
            return true;
        }
        if (ver == 1 && pSize >= 12) {
            value = ReadBE64(p + 4);
            return true;
        }
        return false;
    };

    size_t off = 0;
    BoxHeader top;
    bool capturedVideoTraf = false;
    while (ReadBoxHeader(data, off, size, top)) {
        if (BoxIs(top, "moof")) {
            info.hasMoof = true;
            size_t moofEnd = top.offset + top.totalSize;
            size_t mp = top.offset + top.headerSize;
            BoxHeader child;
            while (ReadBoxHeader(data, mp, moofEnd, child)) {
                if (BoxIs(child, "mfhd")) {
                    size_t pSize = child.totalSize - child.headerSize;
                    if (pSize >= 8 && info.sequenceNumber == 0) {
                        info.sequenceNumber = ReadBE32(data + child.offset + child.headerSize + 4);
                    }
                } else if (BoxIs(child, "traf")) {
                    uint32_t trackId = 0;
                    bool hasTfdt = false;
                    uint64_t tfdtVal = 0;
                    bool hasDefaultSampleFlags = false;
                    uint32_t defaultSampleFlags = 0;
                    bool hasTrunFlags = false;
                    uint32_t trunFirstFlags = 0;

                    size_t trafEnd = child.offset + child.totalSize;
                    size_t tp = child.offset + child.headerSize;
                    BoxHeader tc;
                    while (ReadBoxHeader(data, tp, trafEnd, tc)) {
                        const uint8_t* tcp = data + tc.offset + tc.headerSize;
                        size_t tcSize = tc.totalSize - tc.headerSize;
                        if (BoxIs(tc, "tfhd") && tcSize >= 8) {
                            uint32_t tfFlags = (static_cast<uint32_t>(tcp[1]) << 16) |
                                               (static_cast<uint32_t>(tcp[2]) << 8) |
                                               static_cast<uint32_t>(tcp[3]);
                            trackId = ReadBE32(tcp + 4);
                            if ((tfFlags & 0x000020u) != 0) {
                                size_t fo = 8;
                                if (tfFlags & 0x000001u) fo += 8; // base-data-offset
                                if (tfFlags & 0x000002u) fo += 4; // sample-description-index
                                if (tfFlags & 0x000008u) fo += 4; // default-sample-duration
                                if (tfFlags & 0x000010u) fo += 4; // default-sample-size
                                if (fo + 4 <= tcSize) {
                                    defaultSampleFlags = ReadBE32(tcp + fo);
                                    hasDefaultSampleFlags = true;
                                }
                            }
                        } else if (BoxIs(tc, "tfdt")) {
                            if (readTfdt(tcp, tcSize, tfdtVal)) hasTfdt = true;
                        } else if (BoxIs(tc, "trun") && !hasTrunFlags && tcSize >= 8) {
                            uint32_t trFlags = (static_cast<uint32_t>(tcp[1]) << 16) |
                                               (static_cast<uint32_t>(tcp[2]) << 8) |
                                               static_cast<uint32_t>(tcp[3]);
                            uint32_t sampleCount = ReadBE32(tcp + 4);
                            size_t ro = 8;
                            if (trFlags & 0x000001u) ro += 4; // data-offset
                            if ((trFlags & 0x000004u) != 0 && ro + 4 <= tcSize) {
                                trunFirstFlags = ReadBE32(tcp + ro);
                                hasTrunFlags = true;
                            } else if ((trFlags & 0x000400u) != 0 && sampleCount > 0) {
                                size_t so = ro;
                                if (trFlags & 0x000100u) so += 4; // sample-duration
                                if (trFlags & 0x000200u) so += 4; // sample-size
                                if (so + 4 <= tcSize) {
                                    trunFirstFlags = ReadBE32(tcp + so);
                                    hasTrunFlags = true;
                                }
                            }
                        }
                        tp += tc.totalSize;
                    }

                    bool isTarget = (videoTrackId > 0) ? (trackId == videoTrackId) : (!capturedVideoTraf);
                    if (isTarget && !capturedVideoTraf) {
                        capturedVideoTraf = true;
                        if (hasTfdt) {
                            info.hasVideoTfdt = true;
                            info.videoTfdt = tfdtVal;
                        }
                        if (hasTrunFlags) {
                            info.hasKeyframeFlag = true;
                            info.startsWithVideoKeyframe = ((trunFirstFlags & 0x00010000u) == 0);
                        } else if (hasDefaultSampleFlags) {
                            info.hasKeyframeFlag = true;
                            info.startsWithVideoKeyframe = ((defaultSampleFlags & 0x00010000u) == 0);
                        }
                    }
                }
                mp += child.totalSize;
            }
        } else if (BoxIs(top, "mdat")) {
            info.hasMdat = true;
        }
        off += top.totalSize;
    }

    info.valid = (info.hasMoof && info.hasMdat);
    return info;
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

namespace {

constexpr int kBackfillConcurrency = 4;
constexpr uint64_t kMaxPrefetchAhead = 12;
constexpr int kMaxBackfillEpochs = 8;
constexpr uint64_t kNoLiveTimeMaxSteps = 86400;
constexpr auto kProactiveTokenRefreshInterval = std::chrono::minutes(35);

// NEVER use HEAD for Bilibili HLS-fMP4 probing: ov-gotcha207 falsely returns 404 on HEAD.
// Returns HTTP status (200/206 on valid BMFF header, 403/404/etc. on miss/error, 0 on network error).
int ProbeSegmentExists(
    const std::string& startUrl,
    const HlsRecordConfig& cfg,
    const std::atomic<bool>& stopA,
    const std::atomic<bool>& stopB,
    bool& outExists) {
    outExists = false;
    std::string current = startUrl;
    for (int hop = 0; hop < 6; ++hop) {
        if (stopA.load() || stopB.load()) return 0;
        HttpRequest req;
        req.url = current;
        req.userAgent = cfg.userAgent;
        req.referer = cfg.referer;
        req.extraHeaders.emplace_back("Range", "bytes=0-31");
        if (!cfg.origin.empty() && IsBilibiliCookieHost(current)) {
            req.extraHeaders.emplace_back("Origin", cfg.origin);
        }
        if (!cfg.cookie.empty() && IsBilibiliCookieHost(current)) {
            req.cookie = cfg.cookie;
        }
        req.followRedirects = false;
        req.autoDecompress = false;
        req.connectTimeoutMs = 8000;
        req.receiveTimeoutMs = 10000;

        std::vector<uint8_t> head;
        head.reserve(32);
        std::string location;
        int status = 0;
        try {
            status = HttpClient::StreamGet(
                req,
                [&](const uint8_t* data, size_t len, std::optional<int64_t>) -> bool {
                    if (stopA.load() || stopB.load()) return false;
                    size_t take = std::min<size_t>(len, 32 - head.size());
                    if (take > 0) head.insert(head.end(), data, data + take);
                    return head.size() < 8; // Stop as soon as 8 bytes arrive
                },
                &stopA,
                nullptr,
                &location,
                nullptr);
        } catch (...) {
            return 0;
        }

        if (IsRedirectStatus(status) && !location.empty()) {
            current = HttpClient::ResolveRelativeUrl(current, location);
            continue;
        }
        if ((status == 206 || status == 200) && IsValidSegmentTopBox(head.data(), head.size())) {
            outExists = true;
        }
        return status;
    }
    return 0;
}

struct BackfillEpoch {
    std::vector<uint8_t> initBytes;
    Fmp4InitInfo initInfo;
    std::string initDedupKey;
    HlsNumericSegmentRef segRef;
    uint64_t startSeq = 0;
    uint64_t endSeqExclusive = 0;
    int64_t anchorWallUnix = 0;
    uint64_t anchorSeq = 0;
    double targetDurationSec = 1.0;
    bool hasCeilingTfdt = false;
    uint64_t ceilingVideoTfdt = 0;
};

struct BackfillContext {
    HlsRecordConfig cfg;
    std::string effectivePlaylistUrl;
    std::string liveInitKey;
    std::string liveInitUri;
    std::vector<uint8_t> liveInitBytes;
    Fmp4InitInfo liveInitInfo;
    HlsNumericSegmentRef liveSegRef;
    bool hasLiveVideoTfdt = false;
    uint64_t liveVideoTfdt = 0;
    double targetDurationSec = 1.0;
    int64_t liveAnchorWallUnix = 0;
    HlsStreamRecorder::OpenBackfillFn openBackfill;
    HlsStreamRecorder::ClosedBackfillFn onBackfillClosed;
    HlsStreamRecorder::OnBackfillProgressFn onBackfillProgress;
    HlsStreamRecorder::RefreshUrlFn refreshUrl;
};

void RunFmp4BackfillWorker(
    BackfillContext ctx,
    const std::atomic<bool>& stopRequested,
    const std::atomic<bool>& globalStopping) {
    HlsBackfillStats stats;
    stats.active = true;
    auto lastProgressEmit = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    auto emitProgress = [&](bool force) {
        if (!ctx.onBackfillProgress) return;
        auto now = std::chrono::steady_clock::now();
        if (force || (now - lastProgressEmit) >= std::chrono::milliseconds(250)) {
            lastProgressEmit = now;
            ctx.onBackfillProgress(stats);
        }
    };

    struct FinishGuard {
        HlsBackfillStats& stats;
        HlsStreamRecorder::OnBackfillProgressFn& cb;
        ~FinishGuard() {
            stats.active = false;
            if (cb) cb(stats);
        }
    } finishGuard{stats, ctx.onBackfillProgress};

    emitProgress(true);

    std::mutex queryMu;
    std::string sharedQuery = ctx.liveSegRef.query;
    std::string sharedPlaylistUrl = ctx.effectivePlaylistUrl;
    auto lastTokenRefresh = std::chrono::steady_clock::now();
    bool hasRefreshedOnce = false;

    auto getActiveQuery = [&]() -> std::string {
        std::lock_guard lock(queryMu);
        return sharedQuery;
    };
    auto getActivePlaylistUrl = [&]() -> std::string {
        std::lock_guard lock(queryMu);
        return sharedPlaylistUrl;
    };
    auto tryRefreshToken = [&](bool force, const std::string& failedQuery = "") -> bool {
        if (!ctx.refreshUrl || stopRequested.load() || globalStopping.load()) return false;
        {
            std::lock_guard lock(queryMu);
            if (force && !failedQuery.empty() && sharedQuery != failedQuery) {
                return true; // Another worker already refreshed the token
            }
            auto elapsed = std::chrono::steady_clock::now() - lastTokenRefresh;
            if (!force && elapsed < kProactiveTokenRefreshInterval) return false;
            if (force && hasRefreshedOnce && elapsed < std::chrono::seconds(10)) return false;
        }
        std::optional<std::string> refreshed;
        try { refreshed = ctx.refreshUrl(); } catch (...) { return false; }
        if (!refreshed || refreshed->empty()) return false;
        std::string newQuery;
        ExtractQueryFromUrl(*refreshed, newQuery);
        if (newQuery.empty()) return false;
        std::lock_guard lock(queryMu);
        sharedQuery = std::move(newQuery);
        sharedPlaylistUrl = *refreshed;
        lastTokenRefresh = std::chrono::steady_clock::now();
        hasRefreshedOnce = true;
        return true;
    };

    auto probeWithRefresh = [&](const HlsNumericSegmentRef& ref, uint64_t seq, const std::string& extraParam) -> bool {
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (stopRequested.load() || globalStopping.load()) return false;
            HlsNumericSegmentRef copy = ref;
            std::string usedQuery = getActiveQuery();
            copy.query = usedQuery;
            std::string url = copy.BuildUrl(seq, extraParam);
            bool exists = false;
            int status = ProbeSegmentExists(url, ctx.cfg, stopRequested, globalStopping, exists);
            if (status == 403 && attempt == 0 && tryRefreshToken(true, usedQuery)) continue;
            return exists;
        }
        return false;
    };

    double segDur = std::max(0.5, ctx.targetDurationSec);
    uint64_t liveStartSeq = ctx.liveSegRef.sequence;

    // Step 1: Auto-detect Mode A (server-side full timeshift via &tmshift=60) vs Mode B (CDN cache).
    bool serverTimeshift = false;
    {
        std::string probeUrl = AppendOrReplaceQueryParam(getActivePlaylistUrl(), "tmshift", "60");
        std::string eff;
        try {
            auto resp = FetchWithRedirects(probeUrl, ctx.cfg, kMaxPlaylistBytes, true,
                                           eff, stopRequested, globalStopping);
            if (resp.statusCode == 200 && !resp.body.empty()) {
                auto shiftedPl = ParseHlsMediaPlaylist(resp.body, eff);
                if (!shiftedPl.segments.empty()) {
                    auto shiftedRef = ParseNumericM4sSegment(shiftedPl.segments[0].uri);
                    if (shiftedRef) {
                        uint64_t minBackSegs = std::clamp<uint64_t>(
                            static_cast<uint64_t>(std::floor(20.0 / segDur)), 4ULL, 15ULL);
                        bool movedBack = (shiftedRef->sequence < liveStartSeq &&
                                          (liveStartSeq - shiftedRef->sequence) >= minBackSegs);
                        bool diffInit = (!shiftedPl.initDedupKey.empty() && shiftedPl.initDedupKey != ctx.liveInitKey);
                        if (movedBack || diffInit) {
                            serverTimeshift = true;
                        }
                    }
                }
            }
        } catch (...) {}
    }

    if (stopRequested.load() || globalStopping.load()) return;

    stats.serverTimeshift = serverTimeshift;
    const std::string extraParam = serverTimeshift ? "tmshift=60" : "";

    auto computeMaxStepsBack = [&](uint64_t anchorSeq, int64_t anchorWall, const std::string& initUri, bool allowBeforeInit) -> uint64_t {
        uint64_t maxSteps = kNoLiveTimeMaxSteps;
        if (ctx.cfg.liveStartTimeUnix > 0) {
            double bounded = static_cast<double>(anchorWall - ctx.cfg.liveStartTimeUnix) + 15.0;
            maxSteps = (bounded > 0.0) ? static_cast<uint64_t>(std::ceil(bounded / segDur)) : 0;
        }
        if (!allowBeforeInit) {
            if (auto initTs = ParseInitUnixTimestamp(initUri)) {
                double bounded = static_cast<double>(anchorWall - *initTs) + 15.0;
                uint64_t initCap = (bounded > 0.0) ? static_cast<uint64_t>(std::ceil(bounded / segDur)) : 0;
                maxSteps = std::min(maxSteps, initCap);
            }
        }
        return std::min(maxSteps, anchorSeq);
    };

    // Step 2: Unbounded exponential backward probe stopping at the FIRST miss, then binary search.
    auto findEarliestInEpoch = [&](const HlsNumericSegmentRef& ref, uint64_t anchorSeq, uint64_t maxStepsBack) -> std::optional<uint64_t> {
        if (maxStepsBack == 0 || anchorSeq == 0) return std::nullopt;
        if (!probeWithRefresh(ref, anchorSeq - 1, extraParam)) return std::nullopt;

        uint64_t lastHit = 1;
        uint64_t firstMiss = 0;
        uint64_t step = 2;
        while (step <= maxStepsBack) {
            if (stopRequested.load() || globalStopping.load()) return std::nullopt;
            if (probeWithRefresh(ref, anchorSeq - step, extraParam)) {
                lastHit = step;
                if (step == maxStepsBack) break;
                if (step > maxStepsBack / 2) step = maxStepsBack;
                else step *= 2;
            } else {
                firstMiss = step;
                break;
            }
        }

        uint64_t earliestDelta = lastHit;
        if (firstMiss > lastHit + 1) {
            uint64_t lo = lastHit;
            uint64_t hi = firstMiss;
            while (lo + 1 < hi) {
                if (stopRequested.load() || globalStopping.load()) return std::nullopt;
                uint64_t mid = lo + (hi - lo) / 2;
                if (probeWithRefresh(ref, anchorSeq - mid, extraParam)) lo = mid;
                else hi = mid;
            }
            earliestDelta = lo;
        }
        return anchorSeq - earliestDelta;
    };

    // Step 3: Collect epochs (current epoch + any earlier mid-broadcast epochs in Mode A).
    std::vector<BackfillEpoch> epochs;
    {
        uint64_t maxSteps = computeMaxStepsBack(liveStartSeq, ctx.liveAnchorWallUnix, ctx.liveInitUri, serverTimeshift);
        auto earliestOpt = findEarliestInEpoch(ctx.liveSegRef, liveStartSeq, maxSteps);
        if (earliestOpt && *earliestOpt < liveStartSeq) {
            BackfillEpoch cur;
            cur.initBytes = ctx.liveInitBytes;
            cur.initInfo = ctx.liveInitInfo;
            cur.initDedupKey = ctx.liveInitKey;
            cur.segRef = ctx.liveSegRef;
            cur.startSeq = *earliestOpt;
            cur.endSeqExclusive = liveStartSeq;
            cur.anchorWallUnix = ctx.liveAnchorWallUnix;
            cur.anchorSeq = liveStartSeq;
            cur.targetDurationSec = segDur;
            cur.hasCeilingTfdt = ctx.hasLiveVideoTfdt;
            cur.ceilingVideoTfdt = ctx.liveVideoTfdt;
            epochs.push_back(std::move(cur));
        }
    }

    if (serverTimeshift && ctx.cfg.liveStartTimeUnix > 0 && !epochs.empty()) {
        auto coversEpoch = [&](const std::string& dirPrefix, const std::string& filePrefix, uint64_t seq) {
            for (const auto& ep : epochs) {
                if (ep.segRef.dirPrefix == dirPrefix && ep.segRef.filePrefix == filePrefix &&
                    seq >= ep.startSeq && seq < ep.endSeqExclusive) {
                    return true;
                }
            }
            return false;
        };

        int64_t earliestWall = epochs.front().anchorWallUnix -
            static_cast<int64_t>(std::llround(static_cast<double>(epochs.front().anchorSeq - epochs.front().startSeq) * segDur));

        while (earliestWall > ctx.cfg.liveStartTimeUnix + 60 &&
               static_cast<int>(epochs.size()) < kMaxBackfillEpochs &&
               !stopRequested.load() && !globalStopping.load()) {
            int64_t probeShiftSec = (ctx.liveAnchorWallUnix - earliestWall) + 30;
            if (probeShiftSec <= 10) break;
            std::string shiftUrl = AppendOrReplaceQueryParam(getActivePlaylistUrl(), "tmshift", std::to_string(probeShiftSec));
            std::string eff;
            HttpResponse resp;
            try {
                resp = FetchWithRedirects(shiftUrl, ctx.cfg, kMaxPlaylistBytes, true,
                                          eff, stopRequested, globalStopping);
            } catch (...) { break; }
            if (resp.statusCode != 200 || resp.body.empty()) break;

            auto prevPl = ParseHlsMediaPlaylist(resp.body, eff);
            if (!prevPl.isFmp4 || prevPl.initUri.empty() || prevPl.segments.empty()) break;
            auto prevRefOpt = ParseNumericM4sSegment(prevPl.segments[0].uri);
            if (!prevRefOpt) break;
            if (coversEpoch(prevRefOpt->dirPrefix, prevRefOpt->filePrefix, prevRefOpt->sequence)) break;
            if (prevPl.initDedupKey == epochs.front().initDedupKey &&
                prevRefOpt->sequence >= epochs.front().startSeq) {
                break;
            }

            // Fetch previous epoch's init segment (try with tmshift=60 first, fallback without).
            std::string initEff;
            HttpResponse initResp;
            try {
                std::string initUrlShift = AppendOrReplaceQueryParam(prevPl.initUri, "tmshift", "60");
                initResp = FetchWithRedirects(initUrlShift, ctx.cfg, kMaxInitBytes, false,
                                              initEff, stopRequested, globalStopping);
                if (initResp.statusCode != 200 ||
                    !IsValidFmp4Init(reinterpret_cast<const uint8_t*>(initResp.body.data()), initResp.body.size())) {
                    initResp = FetchWithRedirects(prevPl.initUri, ctx.cfg, kMaxInitBytes, false,
                                                  initEff, stopRequested, globalStopping);
                }
            } catch (...) { break; }
            if (initResp.statusCode != 200 ||
                !IsValidFmp4Init(reinterpret_cast<const uint8_t*>(initResp.body.data()), initResp.body.size())) {
                break;
            }

            std::vector<uint8_t> initBytes(reinterpret_cast<const uint8_t*>(initResp.body.data()),
                                           reinterpret_cast<const uint8_t*>(initResp.body.data()) + initResp.body.size());
            auto initInfo = InspectFmp4Init(initBytes.data(), initBytes.size());

            // Walk forward up to +40 segments to find the exact end of this earlier epoch.
            uint64_t prevLast = prevRefOpt->sequence;
            for (uint64_t fwd = 1; fwd <= 40; ++fwd) {
                if (stopRequested.load() || globalStopping.load()) break;
                if (probeWithRefresh(*prevRefOpt, prevRefOpt->sequence + fwd, extraParam)) {
                    prevLast = prevRefOpt->sequence + fwd;
                } else {
                    break;
                }
            }
            uint64_t prevEndExcl = prevLast + 1;
            int64_t prevAnchorWall = ctx.liveAnchorWallUnix - probeShiftSec +
                static_cast<int64_t>(std::llround(static_cast<double>(prevEndExcl - prevRefOpt->sequence) * segDur));
            uint64_t prevMaxSteps = computeMaxStepsBack(prevEndExcl, prevAnchorWall, prevPl.initUri, true);
            uint64_t prevStart = findEarliestInEpoch(*prevRefOpt, prevEndExcl, prevMaxSteps).value_or(prevRefOpt->sequence);

            BackfillEpoch prevEpoch;
            prevEpoch.initBytes = std::move(initBytes);
            prevEpoch.initInfo = std::move(initInfo);
            prevEpoch.initDedupKey = prevPl.initDedupKey;
            prevEpoch.segRef = std::move(*prevRefOpt);
            prevEpoch.startSeq = prevStart;
            prevEpoch.endSeqExclusive = prevEndExcl;
            prevEpoch.anchorWallUnix = prevAnchorWall;
            prevEpoch.anchorSeq = prevEndExcl;
            prevEpoch.targetDurationSec = prevPl.targetDurationSec > 0.1 ? prevPl.targetDurationSec : segDur;
            epochs.insert(epochs.begin(), std::move(prevEpoch));

            earliestWall = epochs.front().anchorWallUnix -
                static_cast<int64_t>(std::llround(static_cast<double>(epochs.front().anchorSeq - epochs.front().startSeq) * epochs.front().targetDurationSec));
        }
    }

    if (epochs.empty() || stopRequested.load() || globalStopping.load()) return;

    double totalEstSec = 0.0;
    for (const auto& ep : epochs) {
        if (ep.endSeqExclusive > ep.startSeq) {
            totalEstSec += static_cast<double>(ep.endSeqExclusive - ep.startSeq) * ep.targetDurationSec;
        }
    }
    stats.estimatedTotalSeconds = totalEstSec;
    emitProgress(true);

    // Step 4: Forward download with 4-way bounded sliding window, strictly ordered writer & auto token refresh.
    for (const auto& epoch : epochs) {
        if (stopRequested.load() || globalStopping.load()) break;
        if (epoch.endSeqExclusive <= epoch.startSeq) continue;

        struct FetchedSeg {
            bool ok = false;
            bool missing = false;
            std::vector<uint8_t> data;
        };

        std::mutex bufMu;
        std::condition_variable cvSpace;
        std::condition_variable cvReady;
        std::map<uint64_t, FetchedSeg> readyBuf;
        uint64_t nextFetchSeq = epoch.startSeq;
        uint64_t nextWriteSeq = epoch.startSeq;
        std::atomic<bool> epochAbort{false};

        auto workerFn = [&]() {
            struct WakeWriterGuard {
                std::condition_variable& cv;
                ~WakeWriterGuard() { cv.notify_all(); }
            } wakeGuard{cvReady};
            while (!stopRequested.load() && !globalStopping.load() && !epochAbort.load()) {
                uint64_t seq = 0;
                {
                    std::unique_lock lock(bufMu);
                    auto spacePred = [&]() {
                        return stopRequested.load() || globalStopping.load() || epochAbort.load() ||
                               nextFetchSeq >= epoch.endSeqExclusive ||
                               (nextFetchSeq - nextWriteSeq) < kMaxPrefetchAhead;
                    };
                    while (!cvSpace.wait_for(lock, std::chrono::milliseconds(100), spacePred)) {}
                    if (stopRequested.load() || globalStopping.load() || epochAbort.load() ||
                        nextFetchSeq >= epoch.endSeqExclusive) {
                        return;
                    }
                    seq = nextFetchSeq++;
                }

                tryRefreshToken(false);

                FetchedSeg result;
                for (int attempt = 0; attempt < 3; ++attempt) {
                    if (stopRequested.load() || globalStopping.load() || epochAbort.load()) break;
                    HlsNumericSegmentRef refCopy = epoch.segRef;
                    std::string usedQuery = getActiveQuery();
                    refCopy.query = usedQuery;
                    std::string url = refCopy.BuildUrl(seq, extraParam);
                    std::string eff;
                    HttpResponse resp;
                    try {
                        resp = FetchWithRedirects(url, ctx.cfg, kMaxSegmentBytes, false,
                                                  eff, stopRequested, globalStopping);
                    } catch (...) {
                        if (stopRequested.load() || globalStopping.load() || epochAbort.load()) break;
                        SleepCancelableMs(250 * (attempt + 1), stopRequested, globalStopping);
                        continue;
                    }
                    if (resp.statusCode == 200 && !resp.body.empty()) {
                        result.ok = true;
                        result.data.assign(reinterpret_cast<const uint8_t*>(resp.body.data()),
                                           reinterpret_cast<const uint8_t*>(resp.body.data()) + resp.body.size());
                        break;
                    }
                    if (resp.statusCode == 404 || resp.statusCode == 410) {
                        result.missing = true;
                        break;
                    }
                    if (resp.statusCode == 403) {
                        if (tryRefreshToken(true, usedQuery)) continue;
                        result.missing = true;
                        break;
                    }
                    SleepCancelableMs(250 * (attempt + 1), stopRequested, globalStopping);
                }

                {
                    std::lock_guard lock(bufMu);
                    readyBuf.emplace(seq, std::move(result));
                }
                cvReady.notify_all();
            }
        };

        int numWorkers = static_cast<int>(std::min<uint64_t>(kBackfillConcurrency, epoch.endSeqExclusive - epoch.startSeq));
        std::vector<std::thread> workers;
        workers.reserve(numWorkers);
        for (int i = 0; i < numWorkers; ++i) workers.emplace_back(workerFn);

        Fmp4Rebaser rebaser;
        rebaser.LoadInitSegment(epoch.initBytes.data(), epoch.initBytes.size());

        uint32_t videoTimescale = 0;
        if (auto tsIt = epoch.initInfo.trackTimescales.find(epoch.initInfo.videoTrackId);
            tsIt != epoch.initInfo.trackTimescales.end()) {
            videoTimescale = tsIt->second;
        }

        std::ofstream out;
        std::filesystem::path chunkPath;
        int64_t chunkStartUnix = 0;
        uint64_t chunkBytes = 0;
        double chunkMediaSec = 0.0;
        bool waitingKeyframe = true;
        bool hasPrevTfdt = false;
        uint64_t prevTfdt = 0;
        uint64_t writtenInChunk = 0;

        auto closeChunk = [&]() {
            if (!out.is_open()) return;
            out.flush();
            out.close();
            if (writtenInChunk == 0) {
                std::error_code ec;
                std::filesystem::remove(chunkPath, ec);
            } else if (ctx.onBackfillClosed) {
                ctx.onBackfillClosed(chunkPath, chunkBytes, chunkStartUnix, chunkMediaSec);
            }
            chunkPath.clear();
            chunkBytes = 0;
            chunkMediaSec = 0.0;
            writtenInChunk = 0;
        };

        auto openChunk = [&](uint64_t seq) -> bool {
            closeChunk();
            double deltaSec = (epoch.anchorSeq >= seq)
                ? static_cast<double>(epoch.anchorSeq - seq) * epoch.targetDurationSec
                : 0.0;
            chunkStartUnix = epoch.anchorWallUnix - static_cast<int64_t>(std::llround(deltaSec));
            chunkPath = ctx.openBackfill(chunkStartUnix);
            if (!chunkPath.parent_path().empty()) {
                std::filesystem::create_directories(chunkPath.parent_path());
            }
            out.open(chunkPath, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) return false;
            rebaser.Reset();
            out.write(reinterpret_cast<const char*>(epoch.initBytes.data()),
                      static_cast<std::streamsize>(epoch.initBytes.size()));
            if (!out.good()) return false;
            chunkBytes = epoch.initBytes.size();
            chunkMediaSec = 0.0;
            writtenInChunk = 0;
            return true;
        };

        while (nextWriteSeq < epoch.endSeqExclusive && !stopRequested.load() && !globalStopping.load()) {
            FetchedSeg seg;
            uint64_t seq = 0;
            {
                std::unique_lock lock(bufMu);
                auto readyPred = [&]() {
                    return stopRequested.load() || globalStopping.load() || readyBuf.contains(nextWriteSeq);
                };
                while (!cvReady.wait_for(lock, std::chrono::milliseconds(100), readyPred)) {}
                if (stopRequested.load() || globalStopping.load()) break;
                seq = nextWriteSeq;
                auto it = readyBuf.find(seq);
                seg = std::move(it->second);
                readyBuf.erase(it);
                ++nextWriteSeq;
            }
            cvSpace.notify_all();

            if (!seg.ok || seg.data.empty()) {
                closeChunk();
                waitingKeyframe = true;
                hasPrevTfdt = false;
                continue;
            }

            auto info = InspectFmp4Segment(seg.data.data(), seg.data.size(), epoch.initInfo.videoTrackId);
            if (!info.valid) {
                closeChunk();
                waitingKeyframe = true;
                hasPrevTfdt = false;
                continue;
            }

            // Strictly prevent any overlap with the live recording start.
            if (epoch.hasCeilingTfdt && info.hasVideoTfdt && info.videoTfdt >= epoch.ceilingVideoTfdt) {
                epochAbort.store(true);
                cvSpace.notify_all();
                break;
            }

            // Detect discontinuity or non-monotonic timestamps.
            if (hasPrevTfdt && info.hasVideoTfdt) {
                if (info.videoTfdt <= prevTfdt) {
                    closeChunk();
                    waitingKeyframe = true;
                    hasPrevTfdt = false;
                } else if (videoTimescale > 0) {
                    double jumpSec = static_cast<double>(info.videoTfdt - prevTfdt) / static_cast<double>(videoTimescale);
                    if (jumpSec > 15.0) {
                        closeChunk();
                        waitingKeyframe = true;
                        hasPrevTfdt = false;
                    }
                }
            }

            if (waitingKeyframe) {
                if (info.hasKeyframeFlag && !info.startsWithVideoKeyframe) {
                    continue;
                }
                waitingKeyframe = false;
            }

            bool wantCut = false;
            if (ctx.cfg.cutMode == 1 && ctx.cfg.cutAmount > 0 &&
                chunkMediaSec >= static_cast<double>(ctx.cfg.cutAmount) * 60.0) {
                wantCut = true;
            } else if (ctx.cfg.cutMode == 2 && ctx.cfg.cutAmount > 0 &&
                       chunkBytes >= static_cast<uint64_t>(ctx.cfg.cutAmount) * 1024ULL * 1024ULL) {
                wantCut = true;
            }

            if (out.is_open() && wantCut && (!info.hasKeyframeFlag || info.startsWithVideoKeyframe)) {
                closeChunk();
            }

            if (!out.is_open()) {
                if (!openChunk(seq)) {
                    epochAbort.store(true);
                    cvSpace.notify_all();
                    break;
                }
            }

            auto processed = rebaser.ProcessSegment(seg.data.data(), seg.data.size());
            out.write(reinterpret_cast<const char*>(processed.data()), static_cast<std::streamsize>(processed.size()));
            if (!out.good()) {
                epochAbort.store(true);
                cvSpace.notify_all();
                break;
            }

            chunkBytes += processed.size();
            chunkMediaSec += epoch.targetDurationSec;
            ++writtenInChunk;
            if ((writtenInChunk & 7) == 0) out.flush();

            if (info.hasVideoTfdt) {
                prevTfdt = info.videoTfdt;
                hasPrevTfdt = true;
            }

            stats.downloadedSegments += 1;
            stats.recoveredSeconds += epoch.targetDurationSec;
            stats.writtenBytes += processed.size();
            emitProgress(false);
        }

        epochAbort.store(true);
        cvSpace.notify_all();
        cvReady.notify_all();
        for (auto& w : workers) {
            if (w.joinable()) w.join();
        }
        closeChunk();
    }
}

} // namespace

HlsStreamRecorder::HlsStreamRecorder(HlsRecordConfig config,
                                     OpenSegmentFn openNext,
                                     ClosedSegmentFn onClosed,
                                     OnValidStreamFn onValidStream,
                                     OnProgressFn onProgress,
                                     OpenBackfillFn openBackfill,
                                     ClosedBackfillFn onBackfillClosed,
                                     OnBackfillProgressFn onBackfillProgress,
                                     RefreshUrlFn refreshUrl)
    : config_(std::move(config)),
      openNext_(std::move(openNext)),
      onClosed_(std::move(onClosed)),
      onValidStream_(std::move(onValidStream)),
      onProgress_(std::move(onProgress)),
      openBackfill_(std::move(openBackfill)),
      onBackfillClosed_(std::move(onBackfillClosed)),
      onBackfillProgress_(std::move(onBackfillProgress)),
      refreshUrl_(std::move(refreshUrl)) {}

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
    bool backfillStarted = false;
    std::thread backfillThread;
    struct BackfillJoinGuard {
        std::thread& th;
        ~BackfillJoinGuard() {
            if (th.joinable()) th.join();
        }
    } backfillJoinGuard{backfillThread};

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
            if (!backfillStarted && config_.enableBackfill && !config_.rawMode && pl.isFmp4 && openBackfill_) {
                backfillStarted = true;
                auto segRefOpt = ParseNumericM4sSegment(seg.uri);
                if (segRefOpt) {
                    auto liveInitInfo = InspectFmp4Init(currentInitBytes.data(), currentInitBytes.size());
                    auto firstLiveInfo = InspectFmp4Segment(rawPtr, rawLen, liveInitInfo.videoTrackId);
                    BackfillContext bctx;
                    bctx.cfg = config_;
                    bctx.effectivePlaylistUrl = effectivePlaylistUrl;
                    bctx.liveInitKey = currentInitKey;
                    bctx.liveInitUri = pl.initUri;
                    bctx.liveInitBytes = currentInitBytes;
                    bctx.liveInitInfo = std::move(liveInitInfo);
                    bctx.liveSegRef = std::move(*segRefOpt);
                    bctx.hasLiveVideoTfdt = firstLiveInfo.hasVideoTfdt;
                    bctx.liveVideoTfdt = firstLiveInfo.videoTfdt;
                    bctx.targetDurationSec = seg.durationSec > 0.1 ? seg.durationSec : pl.targetDurationSec;
                    bctx.liveAnchorWallUnix = UnixNowSeconds();
                    bctx.openBackfill = openBackfill_;
                    bctx.onBackfillClosed = onBackfillClosed_;
                    bctx.onBackfillProgress = onBackfillProgress_;
                    bctx.refreshUrl = refreshUrl_;
                    backfillThread = std::thread([bctx = std::move(bctx), &stopRequested, &globalStopping]() mutable {
                        try {
                            RunFmp4BackfillWorker(std::move(bctx), stopRequested, globalStopping);
                        } catch (...) {}
                    });
                }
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
