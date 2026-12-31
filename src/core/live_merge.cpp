#include "core/live_merge.hpp"
#include "core/media_download.hpp"
#include "core/utf8.hpp"

#include <json.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>

namespace bili {

namespace {

struct ProbeResult {
    std::string signature;
    double duration = 0.0;
};

ProbeResult ProbeFile(const std::filesystem::path& path, const std::atomic<bool>* cancel) {
    std::string jsonStr = MediaDownload::RunProcess(
        "ffprobe",
        {"-v", "error", "-show_streams", "-show_format", "-show_data_hash", "sha256", "-of", "json", PathToUtf8(path)},
        120000, cancel);
    auto root = nlohmann::json::parse(jsonStr);
    static const char* props[] = {
        "codec_type", "codec_name", "profile", "width", "height", "pix_fmt",
        "sample_rate", "channels", "channel_layout", "time_base", "extradata_hash"
    };
    std::vector<std::string> sigs;
    int videoCount = 0, audioCount = 0;
    for (const auto& s : root.at("streams")) {
        std::string type = s.value("codec_type", "");
        if (type != "video" && type != "audio") continue;
        if (type == "video") ++videoCount; else ++audioCount;
        if (!s.contains("extradata_hash") || !s["extradata_hash"].is_string() || s["extradata_hash"].get<std::string>().empty()) {
            throw std::runtime_error("无法确认流的编码参数一致性。");
        }
        std::string line;
        for (size_t i = 0; i < std::size(props); ++i) {
            if (i > 0) line.push_back('|');
            if (s.contains(props[i])) {
                line += s[props[i]].is_string() ? s[props[i]].get<std::string>() : s[props[i]].dump();
            }
        }
        sigs.push_back(std::move(line));
    }
    if (videoCount != 1 || audioCount != 1) throw std::runtime_error("片段必须恰有一条视频流和一条音频流。");
    const auto& fmt = root.at("format");
    if (!fmt.contains("duration") || !fmt["duration"].is_string()) throw std::runtime_error("无法确认片段时长。");
    double seconds = std::stod(fmt["duration"].get<std::string>());
    if (!std::isfinite(seconds) || seconds <= 0) throw std::runtime_error("无法确认片段时长。");

    std::string joined;
    for (size_t i = 0; i < sigs.size(); ++i) {
        if (i > 0) joined.push_back('\n');
        joined += sigs[i];
    }
    return {joined, seconds};
}

} // namespace

std::vector<std::string> LiveSessionGrouping::RelatedSessions(const std::vector<LiveEvent>& events, int roomId, const std::string& lastSession, int64_t maxGapSeconds) {
    if (lastSession.empty()) return {};
    struct SessionSpan {
        std::string id;
        int64_t start = 0;
        int64_t end = 0;
        bool hasEnd = false;
    };
    std::map<std::string, SessionSpan> byId;
    for (const auto& e : events) {
        if (e.roomId != roomId || e.sessionId.empty()) continue;
        if (e.kind == "started") {
            auto& s = byId[e.sessionId];
            if (s.id.empty()) { s.id = e.sessionId; s.start = e.timeUnix; }
            else s.start = std::min(s.start, e.timeUnix);
        }
    }
    for (const auto& e : events) {
        if (e.roomId != roomId || e.kind != "ended") continue;
        auto it = byId.find(e.sessionId);
        if (it != byId.end()) {
            if (!it->second.hasEnd || e.timeUnix > it->second.end) {
                it->second.end = e.timeUnix;
                it->second.hasEnd = true;
            }
        }
    }
    std::vector<SessionSpan> spans;
    for (const auto& [k, v] : byId) {
        if (v.hasEnd) spans.push_back(v);
    }
    std::sort(spans.begin(), spans.end(), [](const SessionSpan& a, const SessionSpan& b) { return a.start < b.start; });

    int idx = -1;
    for (int i = 0; i < static_cast<int>(spans.size()); ++i) {
        if (EqualsIgnoreCaseAscii(spans[i].id, lastSession)) { idx = i; break; }
    }
    if (idx < 0) return {lastSession};

    std::set<std::string> selected;
    selected.insert(spans[idx].id);
    while (idx > 0) {
        int64_t gap = spans[idx].start - spans[idx - 1].end;
        if (gap < -10 || gap > maxGapSeconds) break;
        selected.insert(spans[--idx].id);
    }
    std::vector<std::string> out;
    for (const auto& s : spans) {
        if (selected.contains(s.id)) out.push_back(s.id);
    }
    return out;
}

std::vector<std::string> LiveSessionGrouping::RelatedFiles(const std::vector<LiveEvent>& events, int roomId, const std::string& lastSession, int64_t maxGapSeconds) {
    auto rel = RelatedSessions(events, roomId, lastSession, maxGapSeconds);
    std::set<std::string> sel(rel.begin(), rel.end());
    std::vector<const LiveEvent*> matched;
    for (const auto& e : events) {
        if (e.roomId == roomId && e.kind == "file" && sel.contains(e.sessionId) && e.path && !Trim(*e.path).empty()) {
            matched.push_back(&e);
        }
    }
    std::stable_sort(matched.begin(), matched.end(), [](const LiveEvent* a, const LiveEvent* b) { return a->timeUnix < b->timeUnix; });
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const auto* e : matched) {
        if (seen.insert(ToLowerAscii(*e->path)).second) out.push_back(*e->path);
    }
    return out;
}

void LiveMerge::Merge(const std::vector<std::string>& files, const std::filesystem::path& destination, const std::atomic<bool>* cancel) {
    if (files.size() < 2) throw std::invalid_argument("至少选择两个录制片段。");
    if (std::filesystem::exists(destination)) throw std::runtime_error("目标文件已存在，请选择其他文件名。");

    std::vector<std::filesystem::path> paths;
    std::set<std::string> seen;
    for (const auto& f : files) {
        if (f.find('\r') != std::string::npos || f.find('\n') != std::string::npos) {
            throw std::runtime_error("片段不存在或文件名不可用。");
        }
        auto full = std::filesystem::absolute(PathFromUtf8(f));
        if (!seen.insert(ToLowerAscii(PathToUtf8(full))).second) throw std::invalid_argument("不能重复选择同一文件。");
        if (!std::filesystem::exists(full)) throw std::runtime_error("片段不存在或文件名不可用。");
        paths.push_back(std::move(full));
    }

    MediaDownload::ValidateMediaTools(nullptr, cancel);

    std::optional<ProbeResult> first;
    double totalDur = 0.0;
    for (const auto& p : paths) {
        auto pr = ProbeFile(p, cancel);
        if (first && pr.signature != first->signature) {
            throw std::runtime_error("片段编码参数不一致，无法安全无损合并。");
        }
        if (!first) first = pr;
        totalDur += pr.duration;
    }

    auto parent = std::filesystem::absolute(destination).parent_path();
    auto listFile = parent / (L".bili-concat-" + ToWide(NewUuidHex()) + L".txt");
    auto tempFile = parent / (L".bili-merged-" + ToWide(NewUuidHex()) + L".mkv");
    bool preserveTemp = false;

    try {
        std::string contents = "ffconcat version 1.0\n";
        for (const auto& p : paths) {
            std::string s = ReplaceAll(PathToUtf8(p), "\\", "/");
            s = ReplaceAll(std::move(s), "'", "'\\''");
            contents += "file '" + s + "'\n";
        }
        WriteAllTextAtomic(listFile, contents);
        int timeoutMs = static_cast<int>(std::clamp(totalDur * 3.0 + 300.0, 600.0, 86400.0) * 1000.0);
        MediaDownload::RunProcess("ffmpeg", {"-nostdin", "-v", "error", "-f", "concat", "-safe", "0", "-i", PathToUtf8(listFile), "-map", "0:v:0", "-map", "0:a:0", "-c", "copy", "-n", PathToUtf8(tempFile)}, timeoutMs, cancel);

        auto res = ProbeFile(tempFile, cancel);
        double tol = std::max(2.0, totalDur * 0.01);
        if (std::abs(res.duration - totalDur) > tol) {
            preserveTemp = true;
            auto review = parent / PathFromUtf8(PathToUtf8(destination.stem()) + "-待检查-" + NewUuidHex().substr(0, 8) + PathToUtf8(destination.extension()));
            std::error_code ec;
            std::filesystem::rename(tempFile, review, ec);
            if (ec) throw std::runtime_error("合并文件时长异常，无法移动结果；临时文件保留于：" + PathToUtf8(tempFile));
            throw std::runtime_error("合并文件时长与片段总时长差异过大；合并结果已保留供检查：" + PathToUtf8(review));
        }
        std::filesystem::rename(tempFile, destination);
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(listFile, ec);
        if (!preserveTemp) std::filesystem::remove(tempFile, ec);
        throw;
    }
    std::error_code ec;
    std::filesystem::remove(listFile, ec);
}

} // namespace bili
