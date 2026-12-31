#include "core/live_engine.hpp"
#include "core/bili_api.hpp"
#include "core/download_naming.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace bili {

namespace {

constexpr const char* kLiveUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

constexpr int kWbiMixinTable[64] = {
    46,47,18,2,53,8,23,32,15,50,10,31,58,3,45,35,27,43,5,49,33,9,42,19,29,28,14,39,12,38,41,13,
    37,48,7,16,24,55,40,61,26,17,0,1,60,51,30,4,22,25,54,21,56,59,6,63,57,62,11,36,20,34,44,52
};

bool HasBuvid3Cookie(const std::string& value) {
    for (const auto& part : Split(value, ';', true)) {
        auto t = Trim(part);
        if (t.size() >= 7 && EqualsIgnoreCaseAscii(std::string_view(t).substr(0, 7), "buvid3=")) return true;
    }
    return false;
}

bool IsMcdnUrl(const std::string& url) {
    return ToLowerAscii(url).find(".mcdn.") != std::string::npos;
}

std::vector<std::string> OrderLiveUrls(const std::vector<std::string>& rawUrls) {
    std::vector<std::string> primary;
    std::vector<std::string> pcdn;
    std::set<std::string> seen;
    for (const auto& u : rawUrls) {
        if (u.empty() || !seen.insert(u).second) continue;
        if (IsMcdnUrl(u)) pcdn.push_back(u);
        else primary.push_back(u);
    }
    primary.insert(primary.end(), pcdn.begin(), pcdn.end());
    return primary;
}

int FormatRank(LiveStreamFormat fmt, bool preferHlsFmp4 = false) {
    if (preferHlsFmp4) {
        switch (fmt) {
            case LiveStreamFormat::HlsFmp4: return 0;
            case LiveStreamFormat::Flv: return 1;
            case LiveStreamFormat::HlsTs: return 2;
        }
    } else {
        switch (fmt) {
            case LiveStreamFormat::Flv: return 0;
            case LiveStreamFormat::HlsFmp4: return 1;
            case LiveStreamFormat::HlsTs: return 2;
        }
    }
    return 9;
}

LiveBackfillStrategy ParseBackfillStrategy(const nlohmann::json& v) {
    if (v.is_number_integer()) {
        int n = v.get<int>();
        if (n == 0) return LiveBackfillStrategy::Disabled;
        if (n == 2) return LiveBackfillStrategy::AllowDowngrade;
        return LiveBackfillStrategy::QualityFirst;
    }
    if (v.is_string()) {
        auto s = v.get<std::string>();
        if (EqualsIgnoreCaseAscii(s, "Disabled")) return LiveBackfillStrategy::Disabled;
        if (EqualsIgnoreCaseAscii(s, "AllowDowngrade")) return LiveBackfillStrategy::AllowDowngrade;
        if (EqualsIgnoreCaseAscii(s, "QualityFirst")) return LiveBackfillStrategy::QualityFirst;
    }
    return LiveBackfillStrategy::QualityFirst;
}

std::string FormatShortDuration(double seconds) {
    int64_t total = std::max<int64_t>(0, std::llround(seconds));
    if (total < 60) return std::to_string(total) + "s";
    int64_t h = total / 3600;
    int64_t m = (total % 3600) / 60;
    int64_t s = total % 60;
    if (h > 0) return std::to_string(h) + "h" + std::to_string(m) + "m";
    if (s == 0) return std::to_string(m) + "m";
    return std::to_string(m) + "m" + std::to_string(s) + "s";
}

std::string BuildPlainQuery(const std::map<std::string, std::string>& params) {
    std::string q;
    for (const auto& [k, v] : params) {
        if (!q.empty()) q.push_back('&');
        q += UrlEncode(k) + "=" + UrlEncode(v);
    }
    return q;
}

LiveRecordMode ParseRecordMode(const nlohmann::json& v) {
    if (v.is_number_integer()) return v.get<int>() == 1 ? LiveRecordMode::RawData : LiveRecordMode::Standard;
    if (v.is_string() && EqualsIgnoreCaseAscii(v.get<std::string>(), "RawData")) return LiveRecordMode::RawData;
    return LiveRecordMode::Standard;
}

LiveCuttingMode ParseCutMode(const nlohmann::json& v) {
    if (v.is_number_integer()) {
        int n = v.get<int>();
        if (n == 1) return LiveCuttingMode::ByTime;
        if (n == 2) return LiveCuttingMode::BySize;
        return LiveCuttingMode::Disabled;
    }
    if (v.is_string()) {
        auto s = v.get<std::string>();
        if (EqualsIgnoreCaseAscii(s, "ByTime")) return LiveCuttingMode::ByTime;
        if (EqualsIgnoreCaseAscii(s, "BySize")) return LiveCuttingMode::BySize;
    }
    return LiveCuttingMode::Disabled;
}

std::filesystem::path MakeRecordingPath(const std::filesystem::path& baseDir, int roomId, const std::string& name, const std::string& title, const std::string& extension = ".flv") {
    auto roomFolder = baseDir / PathFromUtf8(std::to_string(roomId) + "-" + DownloadNaming::SafeComponent(name.empty() ? "room" : name));
    std::filesystem::create_directories(roomFolder);
    std::string stamp = FormatLocalTime(UnixNowSeconds(), "%Y%m%d-%H%M%S");
    std::string stem = "录制-" + std::to_string(roomId) + "-" + stamp + "-" + DownloadNaming::SafeComponent(title.empty() ? "live" : title);
    auto path = roomFolder / PathFromUtf8(stem + extension);
    for (int n = 1; std::filesystem::exists(path); ++n) {
        path = roomFolder / PathFromUtf8(stem + "-" + std::to_string(n) + extension);
    }
    return path;
}

std::filesystem::path MakeBackfillRecordingPath(const std::filesystem::path& baseDir, int roomId, const std::string& name, const std::string& title, int64_t chunkStartUnix) {
    auto roomFolder = baseDir / PathFromUtf8(std::to_string(roomId) + "-" + DownloadNaming::SafeComponent(name.empty() ? "room" : name));
    std::filesystem::create_directories(roomFolder);
    int64_t ts = chunkStartUnix > 0 ? chunkStartUnix : UnixNowSeconds();
    std::string stamp = FormatLocalTime(ts, "%Y%m%d-%H%M%S");
    std::string stem = "录制-" + std::to_string(roomId) + "-" + stamp + "-" + DownloadNaming::SafeComponent(title.empty() ? "live" : title) + "-补录";
    auto path = roomFolder / PathFromUtf8(stem + ".mp4");
    for (int n = 1; std::filesystem::exists(path); ++n) {
        path = roomFolder / PathFromUtf8(stem + "-" + std::to_string(n) + ".mp4");
    }
    return path;
}

std::filesystem::path MakeCloudRecordingPathNoExt(const std::filesystem::path& baseDir, int roomId, const std::string& name, const std::string& title, int64_t chunkStartUnix, const std::string& suffix) {
    auto roomFolder = baseDir / PathFromUtf8(std::to_string(roomId) + "-" + DownloadNaming::SafeComponent(name.empty() ? "room" : name));
    std::filesystem::create_directories(roomFolder);
    int64_t ts = chunkStartUnix > 0 ? chunkStartUnix : UnixNowSeconds();
    std::string stamp = FormatLocalTime(ts, "%Y%m%d-%H%M%S");
    std::string stem = "录制-" + std::to_string(roomId) + "-" + stamp + "-" + DownloadNaming::SafeComponent(title.empty() ? "live" : title) + "-" + suffix;
    auto base = roomFolder / PathFromUtf8(stem);
    auto existsAnyExt = [](const std::filesystem::path& noExt) {
        return std::filesystem::exists(PathFromUtf8(PathToUtf8(noExt) + ".mp4")) ||
               std::filesystem::exists(PathFromUtf8(PathToUtf8(noExt) + ".ts"));
    };
    for (int n = 1; existsAnyExt(base); ++n) {
        base = roomFolder / PathFromUtf8(stem + "-" + std::to_string(n));
    }
    return base;
}

} // namespace

LiveEngine::LiveEngine(std::string cookie, std::optional<std::filesystem::path> stateDirectory, int mergeDelaySeconds)
    : cookie_(std::move(cookie)), userAgent_(kLiveUserAgent), mergeDelaySeconds_(mergeDelaySeconds) {
    stateDir_ = stateDirectory.value_or(LocalAppDataDir() / L"BiliDesktop");
    std::filesystem::create_directories(stateDir_);
    settingsPath_ = stateDir_ / L"live-settings.json";
    journalPath_ = stateDir_ / L"live-events.jsonl";

    auto lockPath = stateDir_ / L"live.lock";
    lockFile_ = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lockFile_ == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("直播录制不可用，请检查录制目录或是否已有另一个实例。");
    }

    try {
        std::vector<std::pair<int, bool>> savedRooms;
        if (std::filesystem::exists(settingsPath_)) {
            auto j = nlohmann::json::parse(ReadAllTextUtf8(settingsPath_));
            if (!j.is_object() || !j.contains("Directory") || !j["Directory"].is_string()) {
                throw std::runtime_error("直播设置无效，未自动覆盖。");
            }
            directory_ = j["Directory"].get<std::string>();
            if (Trim(directory_).empty() || !j.contains("Rooms") || !j["Rooms"].is_array()) {
                throw std::runtime_error("直播设置无效，未自动覆盖。");
            }
            std::set<int> seen;
            for (const auto& r : j["Rooms"]) {
                int rid = r.value("RoomId", 0);
                bool ar = r.value("AutoRecord", true);
                if (rid <= 0 || !seen.insert(rid).second) throw std::runtime_error("直播设置无效，未自动覆盖。");
                savedRooms.emplace_back(rid, ar);
            }
            if (j.contains("Options") && j["Options"].is_object()) {
                const auto& o = j["Options"];
                if (o.contains("Mode")) options_.mode = ParseRecordMode(o["Mode"]);
                if (o.contains("Quality") && o["Quality"].is_string()) options_.quality = o["Quality"].get<std::string>();
                if (o.contains("Cut")) options_.cut = ParseCutMode(o["Cut"]);
                if (o.contains("CutAmount") && o["CutAmount"].is_number_unsigned()) options_.cutAmount = o["CutAmount"].get<uint32_t>();
                if (o.contains("CutOnTitle") && o["CutOnTitle"].is_boolean()) options_.cutOnTitle = o["CutOnTitle"].get<bool>();
                if (o.contains("Danmaku") && o["Danmaku"].is_boolean()) options_.danmaku = o["Danmaku"].get<bool>();
                if (o.contains("SaveCover") && o["SaveCover"].is_boolean()) options_.saveCover = o["SaveCover"].get<bool>();
                if (o.contains("Backfill")) options_.backfill = ParseBackfillStrategy(o["Backfill"]);
                if (o.contains("CloudReplayBackfill") && o["CloudReplayBackfill"].is_boolean()) {
                    options_.cloudReplayBackfill = o["CloudReplayBackfill"].get<bool>();
                }
            }
        } else {
            auto videos = MyVideosDir();
            auto base = videos.empty() ? stateDir_ : videos;
            directory_ = PathToUtf8(base / L"BiliDesktop Live");
        }
        std::filesystem::create_directories(PathFromUtf8(directory_));
        directory_ = PathToUtf8(std::filesystem::absolute(PathFromUtf8(directory_)));

        RecoverInterruptedSessions();

        for (const auto& [rid, ar] : savedRooms) {
            auto entry = std::make_shared<RoomEntry>();
            entry->id = NewUuidDashed();
            entry->roomId = rid;
            entry->autoRecord = ar;
            rooms_.push_back(entry);
        }

        watcher_ = std::thread([this] { WatchLoop(); });
    } catch (...) {
        if (lockFile_ != INVALID_HANDLE_VALUE) {
            CloseHandle(lockFile_);
            lockFile_ = INVALID_HANDLE_VALUE;
        }
        throw;
    }
}

LiveEngine::~LiveEngine() {
    stopping_.store(true);
    StopAll();
    if (watcher_.joinable()) watcher_.join();

    std::vector<std::shared_ptr<RoomEntry>> roomsCopy;
    {
        std::lock_guard lock(mu_);
        roomsCopy = rooms_;
    }
    for (auto& r : roomsCopy) {
        if (r->danmaku) r->danmaku->Stop();
        if (r->recordThread.joinable()) r->recordThread.join();
        r->cloudBackfillCancel.store(true);
        std::lock_guard cl(r->cloudThreadMu);
        if (r->cloudBackfillThread.joinable()) r->cloudBackfillThread.join();
    }
    if (lockFile_ != INVALID_HANDLE_VALUE) {
        CloseHandle(lockFile_);
        lockFile_ = INVALID_HANDLE_VALUE;
    }
}

std::string LiveEngine::DirectoryPath() const { std::lock_guard lock(mu_); return directory_; }
LiveRecordingOptions LiveEngine::Options() const { std::lock_guard lock(mu_); return options_; }
std::optional<std::string> LiveEngine::LastError() const { std::lock_guard lock(errorMu_); return lastError_; }

void LiveEngine::SetError(const std::string& msg, std::optional<int> roomId) {
    std::lock_guard lock(errorMu_);
    lastError_ = msg;
    lastErrorRoomId_ = roomId;
}

void LiveEngine::ClearRoomError(int roomId) {
    std::lock_guard lock(errorMu_);
    if (lastErrorRoomId_ && *lastErrorRoomId_ == roomId) {
        lastError_.reset();
        lastErrorRoomId_.reset();
    }
}

void LiveEngine::UpdateCookie(const std::string& cookie) {
    {
        std::lock_guard lock(mu_);
        cookie_ = cookie;
    }
    {
        std::lock_guard al(authMu_);
        wbiKey_.clear();
        wbiExpires_ = 0;
        wbiCookieSnapshot_.clear();
    }
}

void LiveEngine::UpdateUserAgent(const std::string& userAgent) {
    std::string trimmed = Trim(userAgent);
    if (trimmed.empty()) return;
    std::lock_guard lock(mu_);
    userAgent_ = std::move(trimmed);
}

void LiveEngine::SaveSettingsLocked() {
    nlohmann::json roomsArr = nlohmann::json::array();
    for (const auto& r : rooms_) {
        roomsArr.push_back({{"RoomId", r->roomId}, {"AutoRecord", r->autoRecord}});
    }
    nlohmann::json root = {
        {"Directory", directory_},
        {"Rooms", roomsArr},
        {"Options", {
            {"Mode", static_cast<int>(options_.mode)},
            {"Quality", options_.quality},
            {"Cut", static_cast<int>(options_.cut)},
            {"CutAmount", options_.cutAmount},
            {"CutOnTitle", options_.cutOnTitle},
            {"Danmaku", options_.danmaku},
            {"SaveCover", options_.saveCover},
            {"Backfill", static_cast<int>(options_.backfill)},
            {"CloudReplayBackfill", options_.cloudReplayBackfill},
        }},
    };
    WriteAllTextAtomic(settingsPath_, root.dump());
}

void LiveEngine::AppendEvent(const LiveEvent& ev) {
    try {
        nlohmann::json j = {
            {"Kind", ev.kind},
            {"SessionId", ev.sessionId},
            {"RoomId", ev.roomId},
            {"Time", FormatIsoUtc(ev.timeUnix)},
            {"Path", ev.path.has_value() ? nlohmann::json(*ev.path) : nlohmann::json(nullptr)},
        };
        std::lock_guard lock(journalMu_);
        AppendLineUtf8(journalPath_, j.dump());
    } catch (const std::exception& ex) {
        SetError(std::string("录制事件保存失败：") + ex.what());
    }
}

std::vector<LiveEvent> LiveEngine::ReadEvents() const {
    std::lock_guard lock(journalMu_);
    std::vector<LiveEvent> out;
    if (!std::filesystem::exists(journalPath_)) return out;
    std::ifstream in(journalPath_, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty()) continue;
        try {
            auto j = nlohmann::json::parse(line);
            LiveEvent ev;
            ev.kind = j.value("Kind", "");
            ev.sessionId = j.value("SessionId", "");
            ev.roomId = j.value("RoomId", 0);
            if (j.contains("Time") && j["Time"].is_string()) {
                ev.timeUnix = ParseIsoTimestamp(j["Time"].get<std::string>()).value_or(0);
            }
            if (j.contains("Path") && j["Path"].is_string()) ev.path = j["Path"].get<std::string>();
            out.push_back(std::move(ev));
        } catch (...) {}
    }
    return out;
}

void LiveEngine::RecoverInterruptedSessions() {
    auto events = ReadEvents();
    std::map<std::pair<int, std::string>, int64_t> started;
    std::set<std::pair<int, std::string>> ended;
    for (const auto& e : events) {
        if (e.sessionId.empty()) continue;
        if (e.kind == "started") {
            auto key = std::make_pair(e.roomId, e.sessionId);
            if (!started.contains(key) || e.timeUnix < started[key]) started[key] = e.timeUnix;
        } else if (e.kind == "ended") {
            ended.insert({e.roomId, e.sessionId});
        }
    }
    for (const auto& [key, startTime] : started) {
        if (ended.contains(key)) continue;
        std::set<std::string> closedPaths;
        int64_t maxTime = startTime;
        int fileCount = 0;
        for (const auto& e : events) {
            if (e.roomId == key.first && e.sessionId == key.second && e.kind == "file" && e.path) {
                closedPaths.insert(ToLowerAscii(*e.path));
                if (e.timeUnix > maxTime) maxTime = e.timeUnix;
                ++fileCount;
            }
        }
        for (const auto& e : events) {
            if (e.roomId == key.first && e.sessionId == key.second && e.kind == "file-open" && e.path) {
                std::error_code ec;
                auto full = std::filesystem::absolute(PathFromUtf8(*e.path), ec);
                if (ec) continue;
                auto norm = ToLowerAscii(PathToUtf8(full));
                if (closedPaths.contains(norm)) continue;
                if (!std::filesystem::exists(full, ec) || std::filesystem::file_size(full, ec) == 0) continue;
                closedPaths.insert(norm);
                int64_t t = std::max(e.timeUnix, startTime);
                AppendEvent({"file", key.second, key.first, t, PathToUtf8(full)});
                if (t > maxTime) maxTime = t;
                ++fileCount;
            }
        }
        if (fileCount > 0) {
            AppendEvent({"ended", key.second, key.first, maxTime, std::nullopt});
        }
    }
}

int LiveEngine::ParseRoomId(const std::string& rawInput) {
    std::string input = Trim(rawInput);
    if (!input.empty() && std::all_of(input.begin(), input.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) {
        try { int id = std::stoi(input); if (id > 0) return id; } catch (...) {}
    }
    static const std::regex re(R"(^(?:https?://)?live\.bilibili\.com/(?:blanc/|h5/)?([1-9][0-9]*)(?:[/?#].*)?$)", std::regex::icase);
    std::smatch m;
    if (std::regex_match(input, m, re)) {
        try { return std::stoi(m[1].str()); } catch (...) {}
    }
    throw std::invalid_argument("请输入有效的直播间号码或链接。");
}

std::string LiveEngine::ResolveRoomInput(const std::string& rawInput) {
    std::string input = Trim(rawInput);
    if (StartsWith(ToLowerAscii(input), "b23.tv/")) input = "https://" + input;
    auto u = HttpClient::ParseUrl(input);
    if (!u || !EqualsIgnoreCaseAscii(u->host, "b23.tv")) return input;

    std::string current = input;
    for (int hops = 0; hops < 5; ++hops) {
        auto cu = HttpClient::ParseUrl(current);
        if (!cu || cu->scheme != "https" || !cu->isDefaultPort || cu->hasUserInfo || !EqualsIgnoreCaseAscii(cu->host, "b23.tv")) {
            throw std::invalid_argument("直播短链接无效。");
        }
        HttpRequest req;
        req.url = current;
        req.userAgent = kLiveUserAgent;
        req.followRedirects = false;
        req.connectTimeoutMs = 10000;
        req.receiveTimeoutMs = 10000;
        auto resp = HttpClient::Send(req);
        if (resp.statusCode < 300 || resp.statusCode >= 400 || resp.location.empty()) {
            throw std::runtime_error("无法解析直播短链接。");
        }
        current = HttpClient::ResolveRelativeUrl(current, resp.location);
        auto nu = HttpClient::ParseUrl(current);
        if (!nu || !EqualsIgnoreCaseAscii(nu->host, "b23.tv")) break;
    }
    auto fin = HttpClient::ParseUrl(current);
    if (!fin || fin->scheme != "https" || !fin->isDefaultPort || fin->hasUserInfo || !EqualsIgnoreCaseAscii(fin->host, "live.bilibili.com")) {
        throw std::invalid_argument("直播短链接未指向支持的直播间。");
    }
    return current;
}

std::vector<std::pair<std::string, int>> LiveEngine::ParseQualityPriority(const std::string& priority) {
    std::vector<std::pair<std::string, int>> out;
    static const std::regex re(R"(^(avc|hevc|av1)?(\d{1,6})$)", std::regex::icase);
    for (const auto& raw : Split(priority, ',', true)) {
        std::string token = Trim(raw);
        std::smatch m;
        if (!std::regex_match(token, m, re)) throw std::invalid_argument("录制设置无效，请检查画质优先级和分段数值。");
        std::string codec = ToLowerAscii(m[1].str());
        int qn = std::stoi(m[2].str());
        out.emplace_back(codec, qn);
    }
    if (out.empty()) throw std::invalid_argument("录制设置无效，请检查画质优先级和分段数值。");
    return out;
}

std::string LiveEngine::FormatQnLabel(int qn) {
    switch (qn) {
        case 30000: return "杜比";
        case 25000: return "HDR";
        case 20000: return "4K";
        case 15000: return "2K";
        case 10000: return "原画";
        case 400: return "蓝光";
        case 250: return "超清";
        case 150: return "高清";
        case 80: return "流畅";
        default: return qn > 0 ? ("Q" + std::to_string(qn)) : "";
    }
}

std::string LiveEngine::FormatStreamFormatLabel(LiveStreamFormat format) {
    switch (format) {
        case LiveStreamFormat::Flv: return "FLV";
        case LiveStreamFormat::HlsFmp4: return "fMP4";
        case LiveStreamFormat::HlsTs: return "TS";
    }
    return "";
}

std::vector<LiveStreamChoice> LiveEngine::ParsePlayInfoStreams(const std::string& jsonBody, LivePlayInfoMeta* outMeta) {
    std::vector<LiveStreamChoice> out;
    auto root = nlohmann::json::parse(jsonBody);
    if (root.value("code", -1) != 0) return out;
    const auto& data = root.at("data");
    if (outMeta) {
        outMeta->liveTimeUnix = data.value("live_time", int64_t(0));
        outMeta->uid = data.value("uid", int64_t(0));
        outMeta->supportsTimeshift = false;
        if (data.contains("all_special_types") && data["all_special_types"].is_array()) {
            for (const auto& t : data["all_special_types"]) {
                if (t.is_number_integer() && t.get<int>() == 19) {
                    outMeta->supportsTimeshift = true;
                    break;
                }
            }
        }
    }
    if (!data.contains("playurl_info") || !data["playurl_info"].is_object()) return out;
    const auto& playurl = data["playurl_info"]["playurl"];
    if (!playurl.is_object() || !playurl.contains("stream") || !playurl["stream"].is_array()) return out;

    for (const auto& stream : playurl["stream"]) {
        std::string proto = ToLowerAscii(stream.value("protocol_name", ""));
        if (!stream.contains("format") || !stream["format"].is_array()) continue;
        for (const auto& fmt : stream["format"]) {
            std::string fmtName = ToLowerAscii(fmt.value("format_name", ""));
            std::optional<LiveStreamFormat> streamFmt;
            if (proto == "http_stream" && fmtName == "flv") streamFmt = LiveStreamFormat::Flv;
            else if (proto == "http_hls" && fmtName == "fmp4") streamFmt = LiveStreamFormat::HlsFmp4;
            else if (proto == "http_hls" && fmtName == "ts") streamFmt = LiveStreamFormat::HlsTs;
            if (!streamFmt) continue;

            std::string masterUrl = fmt.value("master_url", "");
            size_t beforeCount = out.size();
            if (fmt.contains("codec") && fmt["codec"].is_array()) {
                for (const auto& codecObj : fmt["codec"]) {
                    std::string codecName = ToLowerAscii(codecObj.value("codec_name", ""));
                    int curQn = codecObj.value("current_qn", 0);
                    std::string baseUrl = codecObj.value("base_url", "");

                    std::vector<int> acceptQn;
                    if (codecObj.contains("accept_qn") && codecObj["accept_qn"].is_array()) {
                        for (const auto& qv : codecObj["accept_qn"]) {
                            if (qv.is_number_integer()) acceptQn.push_back(qv.get<int>());
                        }
                    }

                    std::vector<std::string> rawUrls;
                    if (!baseUrl.empty() && codecObj.contains("url_info") && codecObj["url_info"].is_array()) {
                        for (const auto& ui : codecObj["url_info"]) {
                            std::string host = ui.value("host", "");
                            std::string extra = ui.value("extra", "");
                            if (!host.empty()) rawUrls.push_back(host + baseUrl + extra);
                        }
                    }

                    auto orderedUrls = OrderLiveUrls(rawUrls);
                    if (!orderedUrls.empty() || !acceptQn.empty() || !masterUrl.empty()) {
                        LiveStreamChoice choice;
                        choice.codec = codecName;
                        choice.qn = curQn;
                        choice.urls = std::move(orderedUrls);
                        choice.format = *streamFmt;
                        choice.acceptQn = std::move(acceptQn);
                        choice.masterUrl = masterUrl;
                        out.push_back(std::move(choice));
                    }
                }
            }
            if (out.size() == beforeCount && !masterUrl.empty()) {
                LiveStreamChoice placeholder;
                placeholder.format = *streamFmt;
                placeholder.masterUrl = std::move(masterUrl);
                out.push_back(std::move(placeholder));
            }
        }
    }
    return out;
}

std::vector<LiveStreamChoice> LiveEngine::ParseMasterM3u8Streams(const std::string& m3u8Body, const std::string& baseUrl, LiveStreamFormat format) {
    auto entries = ParseHlsMasterPlaylist(m3u8Body, baseUrl);
    std::map<std::pair<std::string, int>, std::vector<HlsMasterEntry>> grouped;
    for (auto& e : entries) {
        grouped[{e.codec, e.qn}].push_back(std::move(e));
    }

    std::vector<LiveStreamChoice> out;
    for (auto& [key, list] : grouped) {
        std::stable_sort(list.begin(), list.end(), [](const HlsMasterEntry& a, const HlsMasterEntry& b) {
            bool am = IsMcdnUrl(a.url);
            bool bm = IsMcdnUrl(b.url);
            if (am != bm) return !am;
            if (a.order != b.order) return a.order < b.order;
            return a.bandwidth > b.bandwidth;
        });
        std::vector<std::string> rawUrls;
        rawUrls.reserve(list.size());
        for (const auto& e : list) rawUrls.push_back(e.url);

        LiveStreamChoice ch;
        ch.codec = key.first;
        ch.qn = key.second;
        ch.urls = OrderLiveUrls(rawUrls);
        ch.format = format;
        if (!ch.urls.empty()) out.push_back(std::move(ch));
    }
    return out;
}

std::vector<int> LiveEngine::PlanTargetQns(const std::vector<LiveStreamChoice>& probeStreams, const std::string& priority) {
    auto prefs = ParseQualityPriority(priority);
    std::vector<int> out;
    std::set<int> added;
    for (const auto& [prefCodec, prefQn] : prefs) {
        if (added.contains(prefQn)) continue;
        bool supported = false;
        for (const auto& ch : probeStreams) {
            bool codecMatch = prefCodec.empty() || ch.codec.empty() || EqualsIgnoreCaseAscii(ch.codec, prefCodec);
            if (!codecMatch) continue;
            if (!ch.acceptQn.empty()) {
                if (std::find(ch.acceptQn.begin(), ch.acceptQn.end(), prefQn) != ch.acceptQn.end()) {
                    supported = true;
                    break;
                }
            } else if (ch.qn == prefQn) {
                supported = true;
                break;
            }
        }
        if (supported) {
            added.insert(prefQn);
            out.push_back(prefQn);
        }
    }
    return out;
}

std::vector<LiveStreamCandidate> LiveEngine::SelectStreamCandidates(
    const std::vector<LiveStreamChoice>& available,
    const std::string& priority,
    bool allowFallback,
    LiveBackfillStrategy backfillStrategy) {
    auto prefs = ParseQualityPriority(priority);
    std::vector<LiveStreamCandidate> result;
    std::set<std::string> seen;

    auto appendFromChoice = [&](const LiveStreamChoice& ch) {
        for (const auto& u : ch.urls) {
            if (!u.empty() && seen.insert(u).second) {
                result.push_back({u, ch.codec, ch.qn, ch.format});
            }
        }
    };

    const bool preferFmp4 = (backfillStrategy == LiveBackfillStrategy::QualityFirst ||
                             backfillStrategy == LiveBackfillStrategy::AllowDowngrade);

    if (backfillStrategy == LiveBackfillStrategy::AllowDowngrade) {
        // First pass: pick highest-priority HLS-fMP4 stream even if a higher quality exists only as FLV/TS.
        for (const auto& [prefCodec, prefQn] : prefs) {
            for (const auto& ch : available) {
                if (ch.urls.empty() || ch.format != LiveStreamFormat::HlsFmp4) continue;
                bool codecMatch = prefCodec.empty() || EqualsIgnoreCaseAscii(ch.codec, prefCodec);
                if (codecMatch && ch.qn == prefQn) {
                    appendFromChoice(ch);
                }
            }
        }
        // Second pass: remaining FLV and HLS-TS streams as fallback.
        for (const auto& [prefCodec, prefQn] : prefs) {
            for (int rank = 1; rank <= 2; ++rank) {
                for (const auto& ch : available) {
                    if (ch.urls.empty() || FormatRank(ch.format, true) != rank) continue;
                    bool codecMatch = prefCodec.empty() || EqualsIgnoreCaseAscii(ch.codec, prefCodec);
                    if (codecMatch && ch.qn == prefQn) {
                        appendFromChoice(ch);
                    }
                }
            }
        }
    } else {
        for (const auto& [prefCodec, prefQn] : prefs) {
            for (int rank = 0; rank <= 2; ++rank) {
                for (const auto& ch : available) {
                    if (ch.urls.empty() || FormatRank(ch.format, preferFmp4) != rank) continue;
                    bool codecMatch = prefCodec.empty() || EqualsIgnoreCaseAscii(ch.codec, prefCodec);
                    if (codecMatch && ch.qn == prefQn) {
                        appendFromChoice(ch);
                    }
                }
            }
        }
    }

    if (result.empty() && allowFallback) {
        bool hasCodecFilter = false;
        std::set<std::string> allowedCodecs;
        for (const auto& [prefCodec, prefQn] : prefs) {
            if (!prefCodec.empty()) {
                hasCodecFilter = true;
                allowedCodecs.insert(ToLowerAscii(prefCodec));
            }
        }

        std::vector<const LiveStreamChoice*> fallback;
        if (hasCodecFilter) {
            for (const auto& ch : available) {
                if (!ch.urls.empty() && allowedCodecs.contains(ToLowerAscii(ch.codec))) {
                    fallback.push_back(&ch);
                }
            }
        }
        if (fallback.empty()) {
            for (const auto& ch : available) {
                if (!ch.urls.empty()) fallback.push_back(&ch);
            }
        }
        std::stable_sort(fallback.begin(), fallback.end(), [backfillStrategy, preferFmp4](const LiveStreamChoice* a, const LiveStreamChoice* b) {
            if (backfillStrategy == LiveBackfillStrategy::AllowDowngrade) {
                bool af = (a->format == LiveStreamFormat::HlsFmp4);
                bool bf = (b->format == LiveStreamFormat::HlsFmp4);
                if (af != bf) return af;
            }
            if (a->qn != b->qn) return a->qn > b->qn;
            return FormatRank(a->format, preferFmp4) < FormatRank(b->format, preferFmp4);
        });
        for (const auto* ch : fallback) appendFromChoice(*ch);
    }

    return result;
}

std::vector<std::string> LiveEngine::SelectStreamUrls(const std::vector<LiveStreamChoice>& available, const std::string& priority) {
    auto cands = SelectStreamCandidates(available, priority, true);
    std::vector<std::string> out;
    out.reserve(cands.size());
    for (auto& c : cands) out.push_back(std::move(c.url));
    return out;
}

std::shared_ptr<LiveEngine::RoomEntry> LiveEngine::FindRoomLocked(const std::string& id) const {
    for (const auto& r : rooms_) {
        if (r->id == id) return r;
    }
    throw std::runtime_error("直播间不存在。");
}

std::vector<LiveRoomState> LiveEngine::Rooms() const {
    int64_t nowMs = UnixNowMillis();
    std::lock_guard lock(mu_);
    std::vector<LiveRoomState> out;
    out.reserve(rooms_.size());
    for (const auto& r : rooms_) {
        LiveRoomState st;
        st.id = r->id;
        st.roomId = r->roomId;
        st.shortId = r->shortId;
        st.anchorUid = r->anchorUid;
        st.name = r->name;
        st.title = r->title;
        st.coverUrl = r->coverUrl;
        st.streaming = r->streaming;
        st.recording = r->recording.load();
        st.autoRecord = r->autoRecord;
        {
            std::lock_guard ml(r->metricsMu);
            st.cloudBackfilling = r->cloudBackfilling;
            st.cloudBackfillStatus = r->cloudBackfillStatus;
            if (st.recording) {
                if (r->networkMibps && (nowMs - r->networkTimeMs) <= 6000) st.networkMibps = r->networkMibps;
                if (r->durationRatio && (nowMs - r->ratioTimeMs) <= 10000) st.durationRatio = r->durationRatio;
                st.recordingQn = r->recordingQn;
                st.recordingCodec = r->recordingCodec;
                st.recordingFormat = r->recordingFormat;
                st.liveStartTimeUnix = r->liveStartTimeUnix;
                st.backfilling = r->backfilling;
                st.backfillMode = r->backfillMode;
                st.backfillRecoveredSec = r->backfillRecoveredSec;
                st.backfillTotalEstSec = r->backfillTotalEstSec;
            }
        }
        out.push_back(std::move(st));
    }
    return out;
}

void LiveEngine::FetchRoomInfo(const std::shared_ptr<RoomEntry>& room) {
    std::string cookie;
    std::string ua;
    int rid = 0;
    {
        std::lock_guard lock(mu_);
        cookie = cookie_;
        ua = userAgent_;
        rid = room->roomId;
    }
    cookie = EffectiveCookie(cookie);
    HttpRequest req;
    req.url = "https://api.live.bilibili.com/room/v1/Room/get_info?room_id=" + std::to_string(rid);
    req.userAgent = ua;
    req.referer = "https://live.bilibili.com/";
    req.extraHeaders.emplace_back("Origin", "https://live.bilibili.com");
    req.cookie = cookie;
    req.connectTimeoutMs = 10000;
    req.receiveTimeoutMs = 20000;
    auto resp = HttpClient::Send(req);
    if (resp.statusCode == 412) throw std::runtime_error("HTTP 412");
    if (resp.statusCode < 200 || resp.statusCode >= 300) throw std::runtime_error("HTTP " + std::to_string(resp.statusCode));
    auto root = nlohmann::json::parse(resp.body);
    int code = root.value("code", -1);
    if (code != 0) throw std::runtime_error("API " + std::to_string(code));
    const auto& data = root.at("data");
    int realId = data.value("room_id", rid);
    int shortId = data.value("short_id", 0);
    int64_t uid = data.value("uid", int64_t(0));
    std::string title = data.value("title", "");
    std::string cover = data.value("user_cover", "");
    if (cover.empty()) cover = data.value("keyframe", "");
    bool live = (data.value("live_status", 0) == 1);

    std::string uname;
    if (uid > 0) {
        try {
            HttpRequest ureq;
            ureq.url = "https://api.live.bilibili.com/live_user/v1/Master/info?uid=" + std::to_string(uid);
            ureq.userAgent = ua;
            ureq.referer = "https://live.bilibili.com/";
            ureq.extraHeaders.emplace_back("Origin", "https://live.bilibili.com");
            ureq.cookie = cookie;
            auto uresp = HttpClient::Send(ureq);
            if (uresp.statusCode == 200) {
                auto uroot = nlohmann::json::parse(uresp.body);
                if (uroot.value("code", -1) == 0 && uroot.contains("data") && uroot["data"].contains("info")) {
                    uname = uroot["data"]["info"].value("uname", "");
                }
            }
        } catch (...) {}
    }
    if (uname.empty()) uname = "UID " + std::to_string(uid > 0 ? uid : realId);

    std::lock_guard lock(mu_);
    room->roomId = realId;
    room->shortId = shortId;
    if (uid > 0) room->anchorUid = uid;
    room->name = uname;
    room->title = title;
    room->coverUrl = cover;
    room->streaming = live;
}

std::string LiveEngine::EffectiveCookie(const std::string& baseCookie) {
    if (HasBuvid3Cookie(baseCookie)) return baseCookie;
    std::string buvid;
    {
        std::lock_guard lock(authMu_);
        buvid = guestBuvid_;
    }
    if (buvid.empty()) {
        std::string ua;
        {
            std::lock_guard lock(mu_);
            ua = userAgent_;
        }
        try {
            HttpRequest req;
            req.url = "https://api.bilibili.com/x/frontend/finger/spi";
            req.userAgent = ua;
            req.referer = "https://www.bilibili.com/";
            req.cookie = baseCookie;
            req.connectTimeoutMs = 8000;
            req.receiveTimeoutMs = 10000;
            auto resp = HttpClient::Send(req);
            if (resp.statusCode == 200) {
                auto root = nlohmann::json::parse(resp.body);
                if (root.value("code", -1) == 0 && root.contains("data") && root["data"].is_object()) {
                    std::string candidate = root["data"].value("b_3", "");
                    bool valid = !candidate.empty();
                    for (unsigned char ch : candidate) {
                        if (ch < 33 || ch > 126 || ch == ';' || ch == ',') { valid = false; break; }
                    }
                    if (valid) {
                        std::lock_guard lock(authMu_);
                        guestBuvid_ = candidate;
                        buvid = candidate;
                    }
                }
            }
        } catch (...) {}
    }
    if (buvid.empty()) return baseCookie;
    return baseCookie.empty() ? ("buvid3=" + buvid) : (baseCookie + "; buvid3=" + buvid);
}

std::optional<std::string> LiveEngine::GetWbiKey(const std::string& cookie, const std::string& ua) {
    {
        std::lock_guard lock(authMu_);
        if (!wbiKey_.empty() && wbiCookieSnapshot_ == cookie && UnixNowSeconds() < wbiExpires_) {
            return wbiKey_;
        }
    }
    try {
        HttpRequest req;
        req.url = "https://api.bilibili.com/x/web-interface/nav";
        req.userAgent = ua;
        req.referer = "https://www.bilibili.com/";
        req.cookie = cookie;
        req.connectTimeoutMs = 8000;
        req.receiveTimeoutMs = 10000;
        auto resp = HttpClient::Send(req);
        if (resp.statusCode != 200) return std::nullopt;
        auto root = nlohmann::json::parse(resp.body);
        if (!root.contains("data") || !root["data"].is_object()) return std::nullopt;
        const auto& data = root["data"];
        if (!data.contains("wbi_img") || !data["wbi_img"].is_object()) return std::nullopt;
        const auto& wbi = data["wbi_img"];
        auto stem = [&](const char* name) {
            if (!wbi.contains(name) || !wbi[name].is_string()) return std::string{};
            auto u = HttpClient::ParseUrl(wbi[name].get<std::string>());
            if (!u) return std::string{};
            auto slash = u->path.rfind('/');
            std::string fn = (slash == std::string::npos) ? u->path : u->path.substr(slash + 1);
            auto dot = fn.rfind('.');
            return (dot == std::string::npos) ? fn : fn.substr(0, dot);
        };
        std::string raw = stem("img_url") + stem("sub_url");
        if (raw.size() < 64) return std::nullopt;
        std::string key(32, '\0');
        for (int i = 0; i < 32; ++i) key[i] = raw[kWbiMixinTable[i]];
        std::lock_guard lock(authMu_);
        wbiKey_ = key;
        wbiExpires_ = UnixNowSeconds() + 6 * 3600;
        wbiCookieSnapshot_ = cookie;
        return key;
    } catch (...) {
        return std::nullopt;
    }
}

std::vector<LiveStreamChoice> LiveEngine::QueryPlayInfo(int roomId, int qn, const std::string& cookie, const std::string& ua, LivePlayInfoMeta* outMeta) {
    std::map<std::string, std::string> params = {
        {"room_id", std::to_string(roomId)},
        {"no_playurl", "0"},
        {"mask", "1"},
        {"qn", std::to_string(qn)},
        {"platform", "web"},
        {"protocol", "0,1"},
        {"format", "0,1,2"},
        {"codec", "0,1,2"},
        {"dolby", "5"},
        {"panorama", "1"},
        {"hdr_type", "0,1"},
        {"web_location", "444.8"},
    };
    std::string query;
    if (auto key = GetWbiKey(cookie, ua)) {
        query = BiliApi::SignWbi(params, *key, UnixNowSeconds());
    } else {
        query = BuildPlainQuery(params);
    }

    HttpRequest req;
    req.url = "https://api.live.bilibili.com/xlive/web-room/v2/index/getRoomPlayInfo?" + query;
    req.userAgent = ua;
    req.referer = "https://live.bilibili.com/";
    req.extraHeaders.emplace_back("Origin", "https://live.bilibili.com");
    req.cookie = cookie;
    req.connectTimeoutMs = 10000;
    req.receiveTimeoutMs = 20000;
    auto resp = HttpClient::Send(req);
    if (resp.statusCode != 200) return {};
    return ParsePlayInfoStreams(resp.body, outMeta);
}

std::vector<LiveStreamCandidate> LiveEngine::FetchStreamCandidates(int roomId, LiveBackfillStrategy backfillStrategy, LivePlayInfoMeta* outMeta) {
    std::string cookie;
    std::string priority;
    std::string ua;
    {
        std::lock_guard lock(mu_);
        cookie = cookie_;
        priority = options_.quality;
        ua = userAgent_;
    }
    std::string effCookie = EffectiveCookie(cookie);
    auto prefs = ParseQualityPriority(priority);
    std::set<int> triedQns;
    std::set<std::string> fetchedMasters;
    std::vector<LiveStreamChoice> collected;
    LivePlayInfoMeta localMeta;

    auto appendChoices = [&](std::vector<LiveStreamChoice>&& items) {
        for (auto& s : items) collected.push_back(std::move(s));
    };

    auto hasDeliveredQn = [&](int tqn) {
        for (const auto& [prefCodec, prefQn] : prefs) {
            if (prefQn != tqn) continue;
            for (const auto& ch : collected) {
                if (ch.urls.empty() || ch.qn != tqn) continue;
                bool codecMatch = prefCodec.empty() || EqualsIgnoreCaseAscii(ch.codec, prefCodec);
                if (codecMatch) return true;
            }
        }
        return false;
    };

    auto hasDeliveredFmp4ForQn = [&](int tqn) {
        for (const auto& [prefCodec, prefQn] : prefs) {
            if (prefQn != tqn) continue;
            for (const auto& ch : collected) {
                if (ch.urls.empty() || ch.qn != tqn || ch.format != LiveStreamFormat::HlsFmp4) continue;
                bool codecMatch = prefCodec.empty() || EqualsIgnoreCaseAscii(ch.codec, prefCodec);
                if (codecMatch) return true;
            }
        }
        return false;
    };

    auto fetchPendingMasters = [&]() {
        std::vector<std::pair<std::string, LiveStreamFormat>> pending;
        for (const auto& ch : collected) {
            if (!ch.masterUrl.empty() && fetchedMasters.insert(ch.masterUrl).second) {
                pending.emplace_back(ch.masterUrl, ch.format);
            }
        }
        for (const auto& [masterUrl, fmt] : pending) {
            try {
                HttpRequest req;
                req.url = masterUrl;
                req.userAgent = ua;
                req.referer = "https://live.bilibili.com/";
                req.extraHeaders.emplace_back("Origin", "https://live.bilibili.com");
                req.cookie = effCookie;
                req.followRedirects = true;
                req.connectTimeoutMs = 10000;
                req.receiveTimeoutMs = 15000;
                auto resp = HttpClient::Send(req);
                if (resp.statusCode == 200 && !resp.body.empty()) {
                    appendChoices(ParseMasterM3u8Streams(resp.body, masterUrl, fmt));
                }
            } catch (...) {}
        }
    };

    // Phase 1: Probe available qualities via accept_qn.
    int probeQn = (prefs[0].second >= 10000) ? 10000 : prefs[0].second;
    triedQns.insert(probeQn);
    try {
        appendChoices(QueryPlayInfo(roomId, probeQn, effCookie, ua, &localMeta));
    } catch (...) {}

    // Phase 2: Explicitly negotiate highest supported target qn in user priority order.
    std::vector<int> targetQns = PlanTargetQns(collected, priority);
    if (targetQns.empty()) {
        std::set<int> seenQn;
        for (const auto& [prefCodec, prefQn] : prefs) {
            if (seenQn.insert(prefQn).second) targetQns.push_back(prefQn);
        }
    }

    const bool wantFmp4 = (backfillStrategy != LiveBackfillStrategy::Disabled);
    int queriesUsed = 1;
    for (int tqn : targetQns) {
        if (!hasDeliveredQn(tqn) && triedQns.insert(tqn).second && queriesUsed < 4) {
            ++queriesUsed;
            try {
                LivePlayInfoMeta nextMeta;
                appendChoices(QueryPlayInfo(roomId, tqn, effCookie, ua, &nextMeta));
                if (localMeta.liveTimeUnix <= 0 && nextMeta.liveTimeUnix > 0) localMeta.liveTimeUnix = nextMeta.liveTimeUnix;
                if (localMeta.uid <= 0 && nextMeta.uid > 0) localMeta.uid = nextMeta.uid;
                if (nextMeta.supportsTimeshift) localMeta.supportsTimeshift = true;
            } catch (...) {}
        }

        if (wantFmp4 && !hasDeliveredFmp4ForQn(tqn)) {
            fetchPendingMasters();
        } else if (!hasDeliveredQn(tqn)) {
            fetchPendingMasters();
        }

        if (backfillStrategy == LiveBackfillStrategy::AllowDowngrade) {
            if (hasDeliveredFmp4ForQn(tqn)) break;
        } else if (hasDeliveredQn(tqn)) {
            break;
        }
    }

    if (outMeta) *outMeta = localMeta;
    return SelectStreamCandidates(collected, priority, true, backfillStrategy);
}

std::vector<std::string> LiveEngine::FetchStreamUrls(int roomId) {
    auto cands = FetchStreamCandidates(roomId, LiveBackfillStrategy::Disabled, nullptr);
    std::vector<std::string> out;
    out.reserve(cands.size());
    for (auto& c : cands) out.push_back(std::move(c.url));
    return out;
}

std::string LiveEngine::AddRoom(const std::string& input) {
    std::string resolved = ResolveRoomInput(input);
    int rid = ParseRoomId(resolved);

    std::shared_ptr<RoomEntry> room;
    {
        std::lock_guard lock(mu_);
        for (const auto& r : rooms_) {
            if (r->roomId == rid || (r->shortId > 0 && r->shortId == rid)) {
                throw std::runtime_error("直播间已存在。");
            }
        }
        room = std::make_shared<RoomEntry>();
        room->id = NewUuidDashed();
        room->roomId = rid;
        room->autoRecord = false;
        rooms_.push_back(room);
        SaveSettingsLocked();
    }

    try {
        RefreshRoom(room->id);
    } catch (const std::exception& ex) {
        throw std::runtime_error(std::string("直播间已添加，自动录制已暂停；刷新失败：") + ex.what());
    }

    {
        std::lock_guard lock(mu_);
        for (const auto& other : rooms_) {
            if (other->id != room->id && other->roomId == room->roomId) {
                std::erase(rooms_, room);
                SaveSettingsLocked();
                throw std::runtime_error("直播间已存在。");
            }
        }
        room->autoRecord = true;
        SaveSettingsLocked();
    }
    return room->id;
}

void LiveEngine::RemoveRoom(const std::string& id) {
    std::shared_ptr<RoomEntry> room;
    {
        std::lock_guard lock(mu_);
        room = FindRoomLocked(id);
        if (room->recording.load()) throw std::runtime_error("请先停止该直播间的录制。");
        std::erase(rooms_, room);
        SaveSettingsLocked();
    }
    if (room->danmaku) room->danmaku->Stop();
    if (room->recordThread.joinable()) room->recordThread.join();
    room->cloudBackfillCancel.store(true);
    std::lock_guard cl(room->cloudThreadMu);
    if (room->cloudBackfillThread.joinable()) room->cloudBackfillThread.join();
}

void LiveEngine::ToggleAuto(const std::string& id) {
    std::lock_guard lock(mu_);
    auto room = FindRoomLocked(id);
    room->autoRecord = !room->autoRecord;
    room->autoRecordForThisSession = room->autoRecord;
    SaveSettingsLocked();
}

void LiveEngine::RefreshRoom(const std::string& id) {
    std::shared_ptr<RoomEntry> room;
    {
        std::lock_guard lock(mu_);
        room = FindRoomLocked(id);
    }
    ClearRoomError(room->roomId);
    try {
        FetchRoomInfo(room);
    } catch (const std::exception& ex) {
        throw std::runtime_error(std::string("获取直播间信息失败：") + ex.what());
    }
    if (Trim(room->name).empty()) {
        throw std::runtime_error(LastError().value_or("无法获取直播间信息，请检查房间号、网络或登录状态。"));
    }
}

void LiveEngine::StartRoom(const std::string& id, const std::function<bool()>& canStart) {
    RefreshRoom(id);
    if (canStart && !canStart()) return;
    std::shared_ptr<RoomEntry> room;
    {
        std::lock_guard lock(mu_);
        room = FindRoomLocked(id);
        if (!room->streaming) throw std::runtime_error("直播间当前未开播。");
    }
    StartRoomInternal(room);
}

void LiveEngine::StartRoomInternal(const std::shared_ptr<RoomEntry>& room) {
    if (room->recording.exchange(true)) return;
    room->stopRequested.store(false);
    if (room->recordThread.joinable()) room->recordThread.join();
    room->recordThread = std::thread([this, room] { RecordWorker(room); });
}

void LiveEngine::StopRoom(const std::string& id) {
    std::shared_ptr<RoomEntry> room;
    {
        std::lock_guard lock(mu_);
        room = FindRoomLocked(id);
        room->autoRecordForThisSession = false;
    }
    room->stopRequested.store(true);
    {
        std::lock_guard ml(room->metricsMu);
        room->networkMibps.reset();
        room->durationRatio.reset();
    }
}

void LiveEngine::StopAll() {
    std::vector<std::shared_ptr<RoomEntry>> copy;
    {
        std::lock_guard lock(mu_);
        copy = rooms_;
    }
    for (auto& r : copy) {
        r->stopRequested.store(true);
        r->cloudBackfillCancel.store(true);
    }
}

void LiveEngine::SetDirectory(const std::string& path) {
    std::lock_guard lock(mu_);
    for (const auto& r : rooms_) {
        if (r->recording.load()) throw std::runtime_error("请先停止所有录制。");
    }
    if (!std::filesystem::exists(PathFromUtf8(path))) throw std::runtime_error("录制目录不存在。");
    directory_ = PathToUtf8(std::filesystem::absolute(PathFromUtf8(path)));
    SaveSettingsLocked();
}

void LiveEngine::SetOptions(const LiveRecordingOptions& opts) {
    std::lock_guard lock(mu_);
    for (const auto& r : rooms_) {
        if (r->recording.load()) throw std::runtime_error("请先停止所有录制。");
    }
    if (opts.cutAmount == 0) throw std::invalid_argument("录制设置无效，请检查画质优先级和分段数值。");
    ParseQualityPriority(opts.quality);
    if (opts.mode == LiveRecordMode::RawData && (opts.cut != LiveCuttingMode::Disabled || opts.cutOnTitle)) {
        throw std::invalid_argument("原始数据模式不支持分段，请先关闭分段。");
    }
    options_ = opts;
    SaveSettingsLocked();
}

void LiveEngine::RecordWorker(const std::shared_ptr<RoomEntry>& room) {
    std::string sessionId = NewUuidDashed();
    int roomId = 0;
    std::string baseDir, cookie, ua, name, title, coverUrl;
    LiveRecordingOptions opts;
    {
        std::lock_guard lock(mu_);
        roomId = room->roomId;
        baseDir = directory_;
        cookie = cookie_;
        ua = userAgent_;
        name = room->name;
        title = room->title;
        coverUrl = room->coverUrl;
        opts = options_;
    }

    int64_t sessionStartUnix = UnixNowSeconds();
    AppendEvent({"started", sessionId, roomId, sessionStartUnix, std::nullopt});

    // Optional danmaku & title-change watcher
    std::unique_ptr<LiveDanmakuClient> dmClient;
    if (opts.danmaku || opts.cutOnTitle) {
        LiveDanmakuCallbacks cbs;
        cbs.onTitleChanged = [this, room, opts](const std::string& newTitle) {
            {
                std::lock_guard lock(mu_);
                room->title = newTitle;
            }
            if (opts.cutOnTitle && opts.mode == LiveRecordMode::Standard) {
                std::lock_guard sl(room->splitMu);
                if (room->activeSplitTrigger) room->activeSplitTrigger();
            }
        };
        dmClient = std::make_unique<LiveDanmakuClient>(roomId, EffectiveCookie(cookie), std::move(cbs));
        dmClient->Start();
    }

    auto setActiveStreamMeta = [&](int qn, const std::string& codec, LiveStreamFormat fmt) {
        std::lock_guard ml(room->metricsMu);
        room->recordingQn = qn;
        room->recordingCodec = codec;
        room->recordingFormat = FormatStreamFormatLabel(fmt);
    };

    const LiveBackfillStrategy effectiveBackfill =
        (opts.mode == LiveRecordMode::Standard) ? opts.backfill : LiveBackfillStrategy::Disabled;

    bool anyDataRecorded = false;
    bool backfillAttempted = false;
    bool recordedBackfillCapable = false;
    std::atomic<int64_t> earliestCoveredUnix{0};
    auto noteCoveredUnix = [&](int64_t ts) {
        if (ts <= 0) return;
        int64_t cur = earliestCoveredUnix.load();
        while ((cur == 0 || ts < cur) && !earliestCoveredUnix.compare_exchange_weak(cur, ts)) {}
    };
    int64_t activeAnchorUid = 0;
    LivePlayInfoMeta playMeta;
    try {
        auto candidates = FetchStreamCandidates(roomId, effectiveBackfill, &playMeta);
        int64_t prevLiveTime = 0;
        int64_t prevEndUnix = 0;
        {
            std::lock_guard lock(mu_);
            prevLiveTime = room->lastRecordedLiveTimeUnix;
            prevEndUnix = room->lastSessionEndUnix;
            if (playMeta.uid > 0) room->anchorUid = playMeta.uid;
            activeAnchorUid = room->anchorUid;
        }
        if (playMeta.liveTimeUnix > 0 && playMeta.liveTimeUnix != room->lastCloudBackfillLiveTimeUnix) {
            std::lock_guard ml(room->metricsMu);
            if (!room->cloudBackfilling) room->cloudBackfillStatus.clear();
        }
        bool skipBackfillForReconnect = false;
        int64_t backfillStartUnix = playMeta.liveTimeUnix;
        if (playMeta.liveTimeUnix > 0 && prevLiveTime == playMeta.liveTimeUnix && prevEndUnix > 0) {
            int64_t gapSec = sessionStartUnix - prevEndUnix;
            if (gapSec < 20) {
                skipBackfillForReconnect = true;
            } else {
                backfillStartUnix = prevEndUnix + 15;
            }
        }
        {
            std::lock_guard ml(room->metricsMu);
            room->liveStartTimeUnix = playMeta.liveTimeUnix;
        }
        std::string effCookie = EffectiveCookie(cookie);
        if (candidates.empty()) {
            SetError("没有匹配的直播画质，请调整画质优先级。", roomId);
        } else {
            for (const auto& cand : candidates) {
                if (room->stopRequested.load() || stopping_.load()) break;
                try {
                    auto wallStart = std::chrono::steady_clock::now();
                    auto lastStatTime = wallStart;
                    uint64_t bytesSinceStat = 0;

                    auto openNext = [&](const std::string& ext) -> std::filesystem::path {
                        std::string curTitle;
                        { std::lock_guard lock(mu_); curTitle = room->title; }
                        auto p = MakeRecordingPath(PathFromUtf8(baseDir), roomId, name, curTitle, ext);
                        AppendEvent({"file-open", sessionId, roomId, UnixNowSeconds(), PathToUtf8(p)});
                        if (dmClient && opts.danmaku) {
                            auto xmlPath = p;
                            xmlPath.replace_extension(L".xml");
                            dmClient->BeginXmlRecording(xmlPath, UnixNowMillis());
                        }
                        if (opts.saveCover && !coverUrl.empty()) {
                            try {
                                HttpRequest creq;
                                creq.url = StartsWith(coverUrl, "//") ? ("https:" + coverUrl) : coverUrl;
                                creq.userAgent = ua;
                                creq.connectTimeoutMs = 8000;
                                creq.receiveTimeoutMs = 10000;
                                auto cresp = HttpClient::Send(creq, &room->stopRequested);
                                if (cresp.statusCode == 200 && !cresp.body.empty()) {
                                    auto imgPath = p;
                                    imgPath.replace_extension(L".jpg");
                                    WriteAllBytesAtomic(imgPath, cresp.body.data(), cresp.body.size());
                                }
                            } catch (...) {}
                        }
                        return p;
                    };

                    auto onClosed = [&](const std::filesystem::path& p, uint64_t bytes) {
                        if (dmClient && opts.danmaku) dmClient->EndXmlRecording();
                        if (bytes == 0) {
                            AppendEvent({"empty-file", sessionId, roomId, UnixNowSeconds(), PathToUtf8(p)});
                            SetError("录制文件为空，未收到有效数据。", roomId);
                        } else {
                            ClearRoomError(roomId);
                            AppendEvent({"file", sessionId, roomId, UnixNowSeconds(), PathToUtf8(p)});
                        }
                    };

                    if (cand.format == LiveStreamFormat::Flv) {
                        HttpRequest req;
                        req.url = cand.url;
                        req.userAgent = ua;
                        req.referer = "https://live.bilibili.com/";
                        req.followRedirects = true;
                        req.autoDecompress = false;
                        req.connectTimeoutMs = 10000;
                        req.receiveTimeoutMs = 20000;

                        if (opts.mode == LiveRecordMode::Standard) {
                            FlvStreamWriter flv([&] { return openNext(".flv"); }, onClosed, static_cast<int>(opts.cut), opts.cutAmount);
                            {
                                std::lock_guard sl(room->splitMu);
                                room->activeSplitTrigger = [&flv] { flv.RequestSplitOnNextKeyframe(); };
                            }
                            bool validStream = true;
                            bool metaSet = false;
                            HttpClient::StreamGet(req, [&](const uint8_t* data, size_t len, std::optional<int64_t>) -> bool {
                                if (room->stopRequested.load() || stopping_.load()) return false;
                                if (!flv.Feed(data, len)) {
                                    validStream = false;
                                    SetError("直播线路未返回有效数据，正在尝试备用线路。", roomId);
                                    return false;
                                }
                                if (flv.HasValidHeader()) {
                                    if (!anyDataRecorded) noteCoveredUnix(UnixNowSeconds());
                                    anyDataRecorded = true;
                                    ClearRoomError(roomId);
                                    if (!metaSet) {
                                        metaSet = true;
                                        setActiveStreamMeta(cand.qn, cand.codec, LiveStreamFormat::Flv);
                                    }
                                }
                                bytesSinceStat += len;
                                auto now = std::chrono::steady_clock::now();
                                double sec = std::chrono::duration<double>(now - lastStatTime).count();
                                if (sec >= 1.0) {
                                    double mibps = (static_cast<double>(bytesSinceStat) / 1048576.0) / sec;
                                    double wallSec = std::chrono::duration<double>(now - wallStart).count();
                                    double ratio = wallSec > 0.5 ? (flv.TotalMediaDurationSeconds() / wallSec) : 1.0;
                                    std::lock_guard ml(room->metricsMu);
                                    room->networkMibps = mibps;
                                    room->networkTimeMs = UnixNowMillis();
                                    room->durationRatio = ratio;
                                    room->ratioTimeMs = room->networkTimeMs;
                                    bytesSinceStat = 0;
                                    lastStatTime = now;
                                }
                                return true;
                            }, &room->stopRequested);
                            {
                                std::lock_guard sl(room->splitMu);
                                room->activeSplitTrigger = nullptr;
                            }
                            flv.Close();
                            if (validStream && anyDataRecorded) break;
                        } else {
                            // RawData mode: check FLV header first, then write raw bytes directly
                            std::ofstream rawOut;
                            std::filesystem::path rawPath;
                            uint64_t rawBytes = 0;
                            std::vector<uint8_t> headBuf;
                            bool headerOk = false;
                            bool badHeader = false;
                            HttpClient::StreamGet(req, [&](const uint8_t* data, size_t len, std::optional<int64_t>) -> bool {
                                if (room->stopRequested.load() || stopping_.load()) return false;
                                if (!headerOk) {
                                    headBuf.insert(headBuf.end(), data, data + len);
                                    if (headBuf.size() < 9) return true;
                                    if (headBuf[0] != 'F' || headBuf[1] != 'L' || headBuf[2] != 'V') {
                                        badHeader = true;
                                        SetError("直播线路未返回有效数据，正在尝试备用线路。", roomId);
                                        return false;
                                    }
                                    headerOk = true;
                                    rawPath = openNext(".flv");
                                    rawOut.open(rawPath, std::ios::binary | std::ios::trunc);
                                    rawOut.write(reinterpret_cast<const char*>(headBuf.data()), static_cast<std::streamsize>(headBuf.size()));
                                    rawBytes += headBuf.size();
                                    headBuf.clear();
                                    if (!anyDataRecorded) noteCoveredUnix(UnixNowSeconds());
                                    anyDataRecorded = true;
                                    ClearRoomError(roomId);
                                    setActiveStreamMeta(cand.qn, cand.codec, LiveStreamFormat::Flv);
                                } else {
                                    rawOut.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
                                    rawBytes += len;
                                }
                                bytesSinceStat += len;
                                auto now = std::chrono::steady_clock::now();
                                double sec = std::chrono::duration<double>(now - lastStatTime).count();
                                if (sec >= 1.0) {
                                    double mibps = (static_cast<double>(bytesSinceStat) / 1048576.0) / sec;
                                    std::lock_guard ml(room->metricsMu);
                                    room->networkMibps = mibps;
                                    room->networkTimeMs = UnixNowMillis();
                                    bytesSinceStat = 0;
                                    lastStatTime = now;
                                }
                                return true;
                            }, &room->stopRequested);
                            if (rawOut.is_open()) {
                                rawOut.flush();
                                rawOut.close();
                                onClosed(rawPath, rawBytes);
                            }
                            if (!badHeader && anyDataRecorded) break;
                        }
                    } else {
                        HlsRecordConfig hcfg;
                        hcfg.url = cand.url;
                        hcfg.userAgent = ua;
                        hcfg.referer = "https://live.bilibili.com/";
                        hcfg.origin = "https://live.bilibili.com";
                        hcfg.cookie = effCookie;
                        hcfg.rawMode = (opts.mode == LiveRecordMode::RawData);
                        hcfg.cutMode = static_cast<int>(opts.cut);
                        hcfg.cutAmount = opts.cutAmount;
                        hcfg.expectFmp4 = (cand.format == LiveStreamFormat::HlsFmp4);
                        const bool useBackfill = (cand.format == LiveStreamFormat::HlsFmp4 &&
                                                  effectiveBackfill != LiveBackfillStrategy::Disabled &&
                                                  !skipBackfillForReconnect);
                        hcfg.enableBackfill = useBackfill;
                        hcfg.liveStartTimeUnix = backfillStartUnix;
                        hcfg.hintServerTimeshift = playMeta.supportsTimeshift;

                        std::atomic<bool> backfillStartLogged{false};
                        std::atomic<bool> backfillWasActive{false};
                        std::mutex bfPathMu;
                        std::map<std::string, int64_t> bfEvTimes;

                        HlsStreamRecorder::OpenBackfillFn openBackfillFn = nullptr;
                        HlsStreamRecorder::ClosedBackfillFn closedBackfillFn = nullptr;
                        HlsStreamRecorder::OnBackfillProgressFn progressBackfillFn = nullptr;
                        HlsStreamRecorder::RefreshUrlFn refreshUrlFn = nullptr;

                        if (useBackfill) {
                            backfillAttempted = true;
                            openBackfillFn = [&](int64_t chunkStartUnix) -> std::filesystem::path {
                                std::string curTitle;
                                { std::lock_guard lock(mu_); curTitle = room->title; }
                                if (!backfillStartLogged.exchange(true)) {
                                    AppendEvent({"backfill-start", sessionId, roomId, UnixNowSeconds(), std::nullopt});
                                }
                                auto p = MakeBackfillRecordingPath(PathFromUtf8(baseDir), roomId, name, curTitle, chunkStartUnix);
                                int64_t maxAllowed = std::max<int64_t>(0, sessionStartUnix - 1);
                                int64_t evTime = std::min(chunkStartUnix > 0 ? chunkStartUnix : maxAllowed, maxAllowed);
                                {
                                    std::lock_guard bl(bfPathMu);
                                    bfEvTimes[PathToUtf8(p)] = evTime;
                                }
                                AppendEvent({"file-open", sessionId, roomId, evTime, PathToUtf8(p)});
                                return p;
                            };
                            closedBackfillFn = [&](const std::filesystem::path& p, uint64_t bytes, int64_t chunkStartUnix, double) {
                                int64_t maxAllowed = std::max<int64_t>(0, sessionStartUnix - 1);
                                int64_t evTime = std::min(chunkStartUnix > 0 ? chunkStartUnix : maxAllowed, maxAllowed);
                                std::string pStr = PathToUtf8(p);
                                {
                                    std::lock_guard bl(bfPathMu);
                                    auto it = bfEvTimes.find(pStr);
                                    if (it != bfEvTimes.end()) {
                                        evTime = it->second;
                                        bfEvTimes.erase(it);
                                    }
                                }
                                if (bytes > 0) {
                                    if (chunkStartUnix > 0) noteCoveredUnix(chunkStartUnix);
                                    AppendEvent({"file", sessionId, roomId, evTime, pStr});
                                } else {
                                    AppendEvent({"empty-file", sessionId, roomId, evTime, pStr});
                                }
                            };
                            progressBackfillFn = [&](const HlsBackfillStats& stats) {
                                {
                                    std::lock_guard ml(room->metricsMu);
                                    room->backfilling = stats.active;
                                    room->backfillMode = stats.serverTimeshift ? "timeshift" : "cdn";
                                    room->backfillRecoveredSec = stats.recoveredSeconds;
                                    room->backfillTotalEstSec = stats.estimatedTotalSeconds;
                                }
                                if (stats.active) {
                                    backfillWasActive.store(true);
                                } else if (backfillWasActive.exchange(false) && stats.recoveredSeconds > 0.0) {
                                    std::string summary = std::string(stats.serverTimeshift ? "timeshift " : "cdn ") +
                                                          FormatShortDuration(stats.recoveredSeconds);
                                    AppendEvent({"backfill-complete", sessionId, roomId, UnixNowSeconds(), summary});
                                }
                            };
                            refreshUrlFn = [this, roomId, effectiveBackfill, cand]() -> std::optional<std::string> {
                                auto fresh = FetchStreamCandidates(roomId, effectiveBackfill, nullptr);
                                auto origParsed = HttpClient::ParseUrl(cand.url);
                                std::string origHost = origParsed ? ToLowerAscii(origParsed->host) : "";
                                std::optional<std::string> fallbackUrl;
                                for (const auto& fc : fresh) {
                                    if (fc.format != LiveStreamFormat::HlsFmp4) continue;
                                    if (fc.qn != cand.qn || !EqualsIgnoreCaseAscii(fc.codec, cand.codec)) continue;
                                    auto fp = HttpClient::ParseUrl(fc.url);
                                    if (fp && !origHost.empty() && ToLowerAscii(fp->host) == origHost) {
                                        return fc.url;
                                    }
                                    if (!fallbackUrl) fallbackUrl = fc.url;
                                }
                                return fallbackUrl;
                            };
                        }

                        HlsStreamRecorder hls(
                            hcfg,
                            openNext,
                            onClosed,
                            [&](bool isFmp4) {
                                if (!anyDataRecorded) noteCoveredUnix(UnixNowSeconds());
                                anyDataRecorded = true;
                                if (isFmp4 && useBackfill) recordedBackfillCapable = true;
                                ClearRoomError(roomId);
                                setActiveStreamMeta(cand.qn, cand.codec, isFmp4 ? LiveStreamFormat::HlsFmp4 : LiveStreamFormat::HlsTs);
                            },
                            [&](uint64_t bytesDelta, double totalMediaSeconds) {
                                bytesSinceStat += bytesDelta;
                                auto now = std::chrono::steady_clock::now();
                                double sec = std::chrono::duration<double>(now - lastStatTime).count();
                                if (sec >= 1.0) {
                                    double mibps = (static_cast<double>(bytesSinceStat) / 1048576.0) / sec;
                                    double wallSec = std::chrono::duration<double>(now - wallStart).count();
                                    double ratio = wallSec > 0.5 ? (totalMediaSeconds / wallSec) : 1.0;
                                    std::lock_guard ml(room->metricsMu);
                                    room->networkMibps = mibps;
                                    room->networkTimeMs = UnixNowMillis();
                                    if (!hcfg.rawMode) {
                                        room->durationRatio = ratio;
                                        room->ratioTimeMs = room->networkTimeMs;
                                    }
                                    bytesSinceStat = 0;
                                    lastStatTime = now;
                                }
                            },
                            std::move(openBackfillFn),
                            std::move(closedBackfillFn),
                            std::move(progressBackfillFn),
                            std::move(refreshUrlFn));
                        {
                            std::lock_guard sl(room->splitMu);
                            room->activeSplitTrigger = [&hls] { hls.RequestSplitOnNextKeyframe(); };
                        }
                        bool ok = hls.Run(room->stopRequested, stopping_);
                        {
                            std::lock_guard sl(room->splitMu);
                            room->activeSplitTrigger = nullptr;
                        }
                        if (ok) break;
                        SetError("直播线路未返回有效数据，正在尝试备用线路。", roomId);
                    }
                } catch (const std::exception& ex) {
                    if (!anyDataRecorded) {
                        SetError(std::string("直播线路连接失败，正在尝试备用线路。") + " (" + ex.what() + ")", roomId);
                    }
                }
            }
        }
    } catch (const std::exception& ex) {
        SetError(std::string("录制启动失败：") + ex.what(), roomId);
    }

    if (dmClient) dmClient->Stop();
    if (anyDataRecorded && playMeta.liveTimeUnix > 0) {
        std::lock_guard lock(mu_);
        room->lastRecordedLiveTimeUnix = playMeta.liveTimeUnix;
        room->lastSessionEndUnix = UnixNowSeconds();
    }
    if (effectiveBackfill != LiveBackfillStrategy::Disabled && anyDataRecorded && !recordedBackfillCapable && !backfillAttempted) {
        AppendEvent({"backfill-unavailable", sessionId, roomId, UnixNowSeconds(), "当前录制线路非 HLS-fMP4，已跳过前段回溯"});
    }
    {
        std::lock_guard ml(room->metricsMu);
        room->networkMibps.reset();
        room->durationRatio.reset();
        room->recordingQn = 0;
        room->recordingCodec.clear();
        room->recordingFormat.clear();
        room->backfilling = false;
        room->backfillMode.clear();
        room->backfillRecoveredSec = 0.0;
        room->backfillTotalEstSec = 0.0;
    }
    room->recording.store(false);
    AppendEvent({"ended", sessionId, roomId, UnixNowSeconds(), std::nullopt});

    if (!stopping_.load() && anyDataRecorded) {
        std::thread([this, sessionId, roomId, room] {
            ScheduleAutoMerge(sessionId, roomId, room, true);
        }).detach();
    }

    if (!stopping_.load() && anyDataRecorded &&
        effectiveBackfill != LiveBackfillStrategy::Disabled &&
        opts.cloudReplayBackfill &&
        playMeta.liveTimeUnix > 0 &&
        !LiveReplayClient::ExtractCookieValue(cookie, "SESSDATA").empty()) {
        int64_t ec = earliestCoveredUnix.load();
        int64_t uncoveredGap = (ec > playMeta.liveTimeUnix) ? (ec - playMeta.liveTimeUnix) : 0;
        if (uncoveredGap > 60) {
            bool queued = false;
            {
                std::lock_guard lock(mu_);
                if (room->lastCloudBackfillLiveTimeUnix != playMeta.liveTimeUnix) {
                    RoomEntry::PendingCloudBackfill job;
                    job.sessionId = sessionId;
                    job.roomId = roomId;
                    job.anchorUid = activeAnchorUid > 0 ? activeAnchorUid : room->anchorUid;
                    job.anchorName = name;
                    job.title = title;
                    job.liveTimeUnix = playMeta.liveTimeUnix;
                    job.missingEndUnix = ec;
                    job.sessionStartUnix = sessionStartUnix;
                    job.baseDir = baseDir;
                    job.queuedAtUnix = UnixNowSeconds();
                    room->pendingCloudBackfill = std::move(job);
                    queued = true;
                }
            }
            if (queued) {
                MaybeStartCloudBackfill(room);
            }
        }
    }
}

LiveReplayConfig LiveEngine::BuildReplayConfigLocked() const {
    LiveReplayConfig cfg;
    cfg.cookie = cookie_;
    cfg.userAgent = userAgent_;
    return cfg;
}

LiveReplayListResult LiveEngine::ListRoomCloudReplays(const std::string& roomUuid, int timeRange, const std::atomic<bool>* cancel) {
    int rid = 0;
    int64_t uid = 0;
    std::shared_ptr<RoomEntry> room;
    LiveReplayConfig cfg;
    {
        std::lock_guard lock(mu_);
        room = FindRoomLocked(roomUuid);
        rid = room->roomId;
        uid = room->anchorUid;
        cfg = BuildReplayConfigLocked();
    }
    if (uid <= 0) {
        try {
            FetchRoomInfo(room);
            std::lock_guard lock(mu_);
            rid = room->roomId;
            uid = room->anchorUid;
        } catch (...) {}
    }
    return LiveReplayClient::ListRoomReplays(cfg, rid, uid, timeRange, cancel);
}

std::vector<std::filesystem::path> LiveEngine::DownloadCloudReplay(
    const std::string& roomUuid,
    const LiveReplayEntry& entry,
    bool forceFullMp4,
    const std::function<void(const LiveReplayDownloadProgress&)>& onProgress,
    const std::atomic<bool>* cancel) {
    std::string baseDir, name;
    int roomId = entry.roomId;
    LiveReplayConfig cfg;
    {
        std::lock_guard lock(mu_);
        auto room = FindRoomLocked(roomUuid);
        baseDir = directory_;
        name = room->name;
        if (roomId <= 0) roomId = room->roomId;
        cfg = BuildReplayConfigLocked();
    }

    std::string title = entry.title.empty() ? "replay" : entry.title;
    std::string sessionId = "replay-" + (entry.liveKey.empty() ? NewUuidHex().substr(0, 8) : entry.liveKey);
    std::vector<std::filesystem::path> saved;
    if (forceFullMp4) {
        auto noExt = MakeCloudRecordingPathNoExt(PathFromUtf8(baseDir), roomId, name, title, entry.startTime, "云回放");
        auto destMp4 = PathFromUtf8(PathToUtf8(noExt) + ".mp4");
        auto path = LiveReplayClient::SynthesizeAndDownloadOwnReplayMp4(cfg, entry, destMp4, onProgress, cancel);
        AppendEvent({"cloud-replay-file", sessionId, roomId, entry.startTime > 0 ? entry.startTime : UnixNowSeconds(), PathToUtf8(path)});
        saved.push_back(std::move(path));
    } else {
        auto makePath = [&](int64_t ts, bool isFullMp4) {
            return MakeCloudRecordingPathNoExt(PathFromUtf8(baseDir), roomId, name, title, ts, isFullMp4 ? "云回放" : "云补录");
        };
        saved = LiveReplayClient::DownloadReplaySlicesOrMp4(cfg, entry, entry.startTime, entry.endTime, makePath, onProgress, cancel);
        for (const auto& p : saved) {
            AppendEvent({"cloud-replay-file", sessionId, roomId, entry.startTime > 0 ? entry.startTime : UnixNowSeconds(), PathToUtf8(p)});
        }
    }
    return saved;
}

void LiveEngine::MaybeStartCloudBackfill(const std::shared_ptr<RoomEntry>& room) {
    if (stopping_.load() || room->cloudBackfillCancel.load()) return;
    if (room->cloudBackfillRunning.exchange(true)) return;
    std::optional<RoomEntry::PendingCloudBackfill> job;
    {
        std::lock_guard lock(mu_);
        job = room->pendingCloudBackfill;
    }
    if (!job) {
        room->cloudBackfillRunning.store(false);
        return;
    }
    std::lock_guard cl(room->cloudThreadMu);
    if (room->cloudBackfillThread.joinable()) room->cloudBackfillThread.join();
    room->cloudBackfillThread = std::thread([this, room, job = std::move(*job)]() mutable {
        CloudBackfillWorker(room, std::move(job));
    });
}

void LiveEngine::CloudBackfillWorker(const std::shared_ptr<RoomEntry>& room, RoomEntry::PendingCloudBackfill job) {
    struct RunGuard {
        std::atomic<bool>& running;
        ~RunGuard() { running.store(false); }
    } runGuard{room->cloudBackfillRunning};

    auto sleepCancelableSec = [&](int seconds) -> bool {
        for (int i = 0; i < seconds * 4; ++i) {
            if (stopping_.load() || room->cloudBackfillCancel.load()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        return !stopping_.load() && !room->cloudBackfillCancel.load();
    };

    if (!sleepCancelableSec(10)) return;

    bool stillStreaming = false;
    int64_t anchorUid = job.anchorUid;
    {
        std::lock_guard lock(mu_);
        stillStreaming = room->streaming;
        if (anchorUid <= 0) anchorUid = room->anchorUid;
    }
    if (stillStreaming || anchorUid <= 0) {
        try {
            FetchRoomInfo(room);
            std::lock_guard lock(mu_);
            stillStreaming = room->streaming;
            if (anchorUid <= 0) anchorUid = room->anchorUid;
        } catch (...) {}
    }

    if (stillStreaming) {
        if (UnixNowSeconds() - job.queuedAtUnix > 12 * 3600) {
            std::lock_guard lock(mu_);
            if (room->pendingCloudBackfill && room->pendingCloudBackfill->sessionId == job.sessionId) {
                room->pendingCloudBackfill.reset();
            }
            std::lock_guard ml(room->metricsMu);
            room->cloudBackfilling = false;
            room->cloudBackfillStatus.clear();
        } else {
            std::lock_guard ml(room->metricsMu);
            room->cloudBackfilling = false;
            room->cloudBackfillStatus = "停播后将尝试云回放补全";
        }
        return;
    }

    {
        std::lock_guard lock(mu_);
        if (room->pendingCloudBackfill && room->pendingCloudBackfill->sessionId == job.sessionId) {
            room->pendingCloudBackfill.reset();
        }
        room->lastCloudBackfillLiveTimeUnix = job.liveTimeUnix;
    }
    {
        std::lock_guard ml(room->metricsMu);
        room->cloudBackfilling = true;
        room->cloudBackfillStatus = "检测云回放…";
    }

    LiveReplayConfig cfg;
    {
        std::lock_guard lock(mu_);
        cfg = BuildReplayConfigLocked();
    }

    std::atomic<bool> localCancel{false};
    auto combinedCancel = [&]() { return stopping_.load() || room->cloudBackfillCancel.load(); };
    // Poll until broadcast appears in cloud replay list (up to 20 min total).
    static constexpr int kBackoffSec[] = {15, 20, 30, 45, 60};
    std::optional<LiveReplayEntry> matched;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(20);
    int attempt = 0;

    while (!combinedCancel()) {
        if (LiveReplayClient::ExtractCookieValue(cfg.cookie, "SESSDATA").empty()) {
            AppendEvent({"cloud-backfill-unavailable", job.sessionId, job.roomId, UnixNowSeconds(), "未登录账号，跳过云回放补全"});
            std::lock_guard ml(room->metricsMu);
            room->cloudBackfilling = false;
            room->cloudBackfillStatus.clear();
            return;
        }
        LiveReplayListResult listRes;
        try {
            listRes = LiveReplayClient::ListRoomReplays(cfg, job.roomId, anchorUid, 1, &room->cloudBackfillCancel);
        } catch (...) {
            listRes.status = LiveReplayAuthStatus::ApiError;
        }

        if (listRes.status == LiveReplayAuthStatus::NotLoggedIn ||
            listRes.status == LiveReplayAuthStatus::NoPermission) {
            std::string reason = (listRes.status == LiveReplayAuthStatus::NotLoggedIn)
                ? "未登录账号，跳过云回放补全"
                : "无该主播回放访问权限，已跳过云回放补全";
            AppendEvent({"cloud-backfill-unavailable", job.sessionId, job.roomId, UnixNowSeconds(), reason});
            std::lock_guard ml(room->metricsMu);
            room->cloudBackfilling = false;
            room->cloudBackfillStatus.clear();
            return;
        }
        if (listRes.status == LiveReplayAuthStatus::Ok) {
            matched = LiveReplayClient::MatchReplayForSession(listRes.entries, job.roomId, job.liveTimeUnix);
            if (matched) break;
        }

        if (std::chrono::steady_clock::now() >= deadline) {
            AppendEvent({"cloud-backfill-unavailable", job.sessionId, job.roomId, UnixNowSeconds(), "等待云端回放生成超时"});
            std::lock_guard ml(room->metricsMu);
            room->cloudBackfilling = false;
            room->cloudBackfillStatus.clear();
            return;
        }
        int waitSec = kBackoffSec[std::min<int>(attempt, static_cast<int>(std::size(kBackoffSec)) - 1)];
        ++attempt;
        if (!sleepCancelableSec(waitSec)) return;
        {
            std::lock_guard lock(mu_);
            cfg = BuildReplayConfigLocked();
        }
    }

    (void)localCancel;
    if (!matched || combinedCancel()) {
        std::lock_guard ml(room->metricsMu);
        room->cloudBackfilling = false;
        room->cloudBackfillStatus.clear();
        return;
    }

    AppendEvent({"cloud-backfill-start", job.sessionId, job.roomId, UnixNowSeconds(), matched->liveKey});

    bool usedFullMp4 = false;
    std::vector<int64_t> sliceStartTimes;
    auto makePathNoExt = [&](int64_t ts, bool isFullMp4) {
        if (isFullMp4) usedFullMp4 = true;
        sliceStartTimes.push_back(ts);
        return MakeCloudRecordingPathNoExt(
            PathFromUtf8(job.baseDir), job.roomId, job.anchorName,
            matched->title.empty() ? job.title : matched->title,
            ts, isFullMp4 ? "云回放" : "云补录");
    };

    auto onProg = [&](const LiveReplayDownloadProgress& p) {
        std::string status;
        if (p.phase == "synthesizing") {
            status = "合成云回放…";
        } else if (p.phase == "slice" && p.totalSegments > 0) {
            int pct = static_cast<int>(std::clamp((p.downloadedSegments * 100) / p.totalSegments, 0, 100));
            status = "下载云补录 " + std::to_string(pct) + "%";
        } else if (p.phase == "downloading" && p.totalBytes > 0) {
            int pct = static_cast<int>(std::clamp<uint64_t>((p.downloadedBytes * 100) / p.totalBytes, 0, 100));
            status = "下载云补录 " + std::to_string(pct) + "%";
        } else {
            status = "下载云补录…";
        }
        std::lock_guard ml(room->metricsMu);
        room->cloudBackfillStatus = std::move(status);
    };

    std::vector<std::filesystem::path> saved;
    try {
        saved = LiveReplayClient::DownloadReplaySlicesOrMp4(
            cfg, *matched, matched->startTime, job.missingEndUnix, makePathNoExt, onProg, &room->cloudBackfillCancel);
    } catch (const std::exception& ex) {
        AppendEvent({"cloud-backfill-unavailable", job.sessionId, job.roomId, UnixNowSeconds(), ex.what()});
        std::lock_guard ml(room->metricsMu);
        room->cloudBackfilling = false;
        room->cloudBackfillStatus.clear();
        return;
    }

    int64_t maxAllowed = std::max<int64_t>(0, job.sessionStartUnix - 1);
    for (size_t i = 0; i < saved.size(); ++i) {
        int64_t ts = (i < sliceStartTimes.size() && sliceStartTimes[i] > 0) ? sliceStartTimes[i] : matched->startTime;
        int64_t evTime = std::min(ts > 0 ? ts : maxAllowed, maxAllowed);
        AppendEvent({usedFullMp4 ? "cloud-replay-file" : "cloud-backfill-file", job.sessionId, job.roomId, evTime, PathToUtf8(saved[i])});
    }

    if (!usedFullMp4 && !saved.empty() && !combinedCancel()) {
        std::lock_guard lock(mergeMu_);
        if (!combinedCancel()) {
            auto localFiles = LiveSessionGrouping::RelatedFiles(ReadEvents(), job.roomId, job.sessionId, 120);
            if (!localFiles.empty()) {
                std::vector<std::string> combined;
                combined.reserve(saved.size() + localFiles.size());
                for (const auto& p : saved) combined.push_back(PathToUtf8(p));
                for (const auto& lf : localFiles) combined.push_back(lf);
                auto firstParent = std::filesystem::absolute(PathFromUtf8(localFiles[0])).parent_path();
                std::string cleanSid = ReplaceAll(job.sessionId, "-", "");
                auto output = firstParent / PathFromUtf8("merged-" + cleanSid + "-cloud.mkv");
                if (!std::filesystem::exists(output)) {
                    try {
                        LiveMerge::Merge(combined, output, &stopping_);
                        AppendEvent({"merge-complete", job.sessionId, job.roomId, UnixNowSeconds(), PathToUtf8(output)});
                    } catch (...) {
                        // Silently preserve standalone cloud backfill + local recording files if codec/params differ.
                    }
                }
            }
        }
    }

    int64_t gapSec = (job.missingEndUnix > matched->startTime) ? (job.missingEndUnix - matched->startTime) : 0;
    std::string summary = usedFullMp4 ? "已下载云回放" : ("已云补录 " + FormatShortDuration(static_cast<double>(gapSec)));
    AppendEvent({"cloud-backfill-complete", job.sessionId, job.roomId, UnixNowSeconds(), summary});
    {
        std::lock_guard ml(room->metricsMu);
        room->cloudBackfilling = false;
        room->cloudBackfillStatus = std::move(summary);
    }
}

void LiveEngine::ScheduleAutoMerge(const std::string& sessionId, int roomId, const std::shared_ptr<RoomEntry>& room, bool waitForSettle) {
    if (waitForSettle) {
        for (int i = 0; i < mergeDelaySeconds_ * 4; ++i) {
            if (stopping_.load()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }
    if (stopping_.load()) return;
    if (room && (room->recording.load() || (room->streaming && room->autoRecord && room->autoRecordForThisSession))) return;

    std::lock_guard lock(mergeMu_);
    if (stopping_.load()) return;
    auto files = LiveSessionGrouping::RelatedFiles(ReadEvents(), roomId, sessionId, 120);
    if (files.size() < 2) return;

    auto firstParent = std::filesystem::absolute(PathFromUtf8(files[0])).parent_path();
    std::string cleanSid = ReplaceAll(sessionId, "-", "");
    auto output = firstParent / PathFromUtf8("merged-" + cleanSid + ".mkv");
    if (std::filesystem::exists(output)) {
        AppendEvent({"merge-exists", sessionId, roomId, UnixNowSeconds(), PathToUtf8(output)});
        return;
    }
    AppendEvent({"merge-start", sessionId, roomId, UnixNowSeconds(), PathToUtf8(output)});
    try {
        LiveMerge::Merge(files, output, &stopping_);
        AppendEvent({"merge-complete", sessionId, roomId, UnixNowSeconds(), PathToUtf8(output)});
    } catch (const std::exception& ex) {
        SetError(std::string("片段未合并：") + ex.what(), roomId);
        AppendEvent({"merge-failed", sessionId, roomId, UnixNowSeconds(), ex.what()});
    }
}

void LiveEngine::WatchLoop() {
    while (!stopping_.load()) {
        std::vector<std::shared_ptr<RoomEntry>> copy;
        {
            std::lock_guard lock(mu_);
            copy = rooms_;
        }
        for (auto& room : copy) {
            if (stopping_.load()) return;
            try {
                bool wasStreaming = room->streaming;
                FetchRoomInfo(room);
                if (!room->streaming && wasStreaming) room->autoRecordForThisSession = true;
                if (!room->streaming && !room->cloudBackfillRunning.load()) {
                    bool hasPending = false;
                    {
                        std::lock_guard lock(mu_);
                        hasPending = room->pendingCloudBackfill.has_value();
                    }
                    if (hasPending) MaybeStartCloudBackfill(room);
                }
                if (room->streaming && room->autoRecord && room->autoRecordForThisSession && !room->recording.load()) {
                    StartRoomInternal(room);
                }
            } catch (...) {}
            for (int i = 0; i < 4 && !stopping_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
        }
        for (int i = 0; i < 60 && !stopping_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }
}

} // namespace bili
