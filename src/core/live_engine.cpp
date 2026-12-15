#include "core/live_engine.hpp"
#include "core/download_naming.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace bili {

namespace {

constexpr const char* kLiveUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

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

std::filesystem::path MakeRecordingPath(const std::filesystem::path& baseDir, int roomId, const std::string& name, const std::string& title) {
    auto roomFolder = baseDir / PathFromUtf8(std::to_string(roomId) + "-" + DownloadNaming::SafeComponent(name.empty() ? "room" : name));
    std::filesystem::create_directories(roomFolder);
    std::string stamp = FormatLocalTime(UnixNowSeconds(), "%Y%m%d-%H%M%S");
    std::string stem = "录制-" + std::to_string(roomId) + "-" + stamp + "-" + DownloadNaming::SafeComponent(title.empty() ? "live" : title);
    auto path = roomFolder / PathFromUtf8(stem + ".flv");
    for (int n = 1; std::filesystem::exists(path); ++n) {
        path = roomFolder / PathFromUtf8(stem + "-" + std::to_string(n) + ".flv");
    }
    return path;
}

} // namespace

LiveEngine::LiveEngine(std::string cookie, std::optional<std::filesystem::path> stateDirectory, int mergeDelaySeconds)
    : cookie_(std::move(cookie)), mergeDelaySeconds_(mergeDelaySeconds) {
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
    std::lock_guard lock(mu_);
    cookie_ = cookie;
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
    static const std::regex re(R"(^(avc|hevc)?(\d{1,6})$)", std::regex::icase);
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

std::vector<LiveStreamChoice> LiveEngine::ParsePlayInfoStreams(const std::string& jsonBody) {
    std::vector<LiveStreamChoice> out;
    auto root = nlohmann::json::parse(jsonBody);
    if (root.value("code", -1) != 0) return out;
    const auto& data = root.at("data");
    if (!data.contains("playurl_info") || !data["playurl_info"].is_object()) return out;
    const auto& playurl = data["playurl_info"]["playurl"];
    if (!playurl.is_object() || !playurl.contains("stream") || !playurl["stream"].is_array()) return out;

    for (const auto& stream : playurl["stream"]) {
        if (stream.value("protocol_name", "") != "http_stream") continue;
        if (!stream.contains("format") || !stream["format"].is_array()) continue;
        for (const auto& fmt : stream["format"]) {
            if (fmt.value("format_name", "") != "flv") continue;
            if (!fmt.contains("codec") || !fmt["codec"].is_array()) continue;
            for (const auto& codecObj : fmt["codec"]) {
                std::string codecName = ToLowerAscii(codecObj.value("codec_name", ""));
                int curQn = codecObj.value("current_qn", 0);
                std::string baseUrl = codecObj.value("base_url", "");
                if (baseUrl.empty() || !codecObj.contains("url_info") || !codecObj["url_info"].is_array()) continue;
                LiveStreamChoice choice;
                choice.codec = codecName;
                choice.qn = curQn;
                for (const auto& ui : codecObj["url_info"]) {
                    std::string host = ui.value("host", "");
                    std::string extra = ui.value("extra", "");
                    if (!host.empty()) choice.urls.push_back(host + baseUrl + extra);
                }
                if (!choice.urls.empty()) out.push_back(std::move(choice));
            }
        }
    }
    return out;
}

std::vector<std::string> LiveEngine::SelectStreamUrls(const std::vector<LiveStreamChoice>& available, const std::string& priority) {
    auto prefs = ParseQualityPriority(priority);
    std::vector<std::string> result;
    std::set<std::string> seen;
    for (const auto& [prefCodec, prefQn] : prefs) {
        for (const auto& ch : available) {
            bool codecMatch = prefCodec.empty() || EqualsIgnoreCaseAscii(ch.codec, prefCodec);
            if (codecMatch && ch.qn == prefQn) {
                for (const auto& u : ch.urls) {
                    if (seen.insert(u).second) result.push_back(u);
                }
            }
        }
    }
    // Fallback if server returned a stream whose current_qn wasn't listed verbatim
    if (result.empty()) {
        for (const auto& ch : available) {
            for (const auto& u : ch.urls) {
                if (seen.insert(u).second) result.push_back(u);
            }
        }
    }
    return result;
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
        st.name = r->name;
        st.title = r->title;
        st.coverUrl = r->coverUrl;
        st.streaming = r->streaming;
        st.recording = r->recording.load();
        st.autoRecord = r->autoRecord;
        if (st.recording) {
            std::lock_guard ml(r->metricsMu);
            if (r->networkMibps && (nowMs - r->networkTimeMs) <= 6000) st.networkMibps = r->networkMibps;
            if (r->durationRatio && (nowMs - r->ratioTimeMs) <= 10000) st.durationRatio = r->durationRatio;
        }
        out.push_back(std::move(st));
    }
    return out;
}

void LiveEngine::FetchRoomInfo(const std::shared_ptr<RoomEntry>& room) {
    std::string cookie;
    int rid = 0;
    {
        std::lock_guard lock(mu_);
        cookie = cookie_;
        rid = room->roomId;
    }
    HttpRequest req;
    req.url = "https://api.live.bilibili.com/room/v1/Room/get_info?room_id=" + std::to_string(rid);
    req.userAgent = kLiveUserAgent;
    req.referer = "https://live.bilibili.com/";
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
            ureq.userAgent = kLiveUserAgent;
            ureq.referer = "https://live.bilibili.com/";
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
    room->name = uname;
    room->title = title;
    room->coverUrl = cover;
    room->streaming = live;
}

std::vector<std::string> LiveEngine::FetchStreamUrls(int roomId) {
    std::string cookie;
    std::string priority;
    {
        std::lock_guard lock(mu_);
        cookie = cookie_;
        priority = options_.quality;
    }
    auto prefs = ParseQualityPriority(priority);
    std::set<int> triedQn;
    std::vector<LiveStreamChoice> collected;

    for (const auto& [prefCodec, prefQn] : prefs) {
        if (!triedQn.insert(prefQn).second) continue;
        HttpRequest req;
        req.url = "https://api.live.bilibili.com/xlive/web-room/v2/index/getRoomPlayInfo?room_id=" + std::to_string(roomId) +
                  "&protocol=0,1&format=0,1,2&codec=0,1&qn=" + std::to_string(prefQn) + "&platform=web&ptype=8&dolby=5&panorama=1";
        req.userAgent = kLiveUserAgent;
        req.referer = "https://live.bilibili.com/";
        req.cookie = cookie;
        req.connectTimeoutMs = 10000;
        req.receiveTimeoutMs = 20000;
        try {
            auto resp = HttpClient::Send(req);
            if (resp.statusCode == 200) {
                auto streams = ParsePlayInfoStreams(resp.body);
                for (auto& s : streams) collected.push_back(std::move(s));
                auto matched = SelectStreamUrls(collected, priority);
                if (!matched.empty()) return matched;
            }
        } catch (...) {}
    }
    return SelectStreamUrls(collected, priority);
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
    for (auto& r : copy) r->stopRequested.store(true);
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
    std::string baseDir, cookie, name, title, coverUrl;
    LiveRecordingOptions opts;
    {
        std::lock_guard lock(mu_);
        roomId = room->roomId;
        baseDir = directory_;
        cookie = cookie_;
        name = room->name;
        title = room->title;
        coverUrl = room->coverUrl;
        opts = options_;
    }

    AppendEvent({"started", sessionId, roomId, UnixNowSeconds(), std::nullopt});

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
                std::lock_guard fl(room->flvMu);
                if (room->activeFlv) room->activeFlv->RequestSplitOnNextKeyframe();
            }
        };
        dmClient = std::make_unique<LiveDanmakuClient>(roomId, cookie, std::move(cbs));
        dmClient->Start();
    }

    bool anyDataRecorded = false;
    try {
        auto urls = FetchStreamUrls(roomId);
        if (urls.empty()) {
            SetError("没有匹配的直播画质，请调整画质优先级。", roomId);
        } else {
            for (const auto& streamUrl : urls) {
                if (room->stopRequested.load() || stopping_.load()) break;
                try {
                    HttpRequest req;
                    req.url = streamUrl;
                    req.userAgent = kLiveUserAgent;
                    req.referer = "https://live.bilibili.com/";
                    req.followRedirects = true;
                    req.autoDecompress = false;
                    req.connectTimeoutMs = 10000;
                    req.receiveTimeoutMs = 20000;

                    auto wallStart = std::chrono::steady_clock::now();
                    auto lastStatTime = wallStart;
                    uint64_t bytesSinceStat = 0;

                    auto openNext = [&]() -> std::filesystem::path {
                        std::string curTitle;
                        { std::lock_guard lock(mu_); curTitle = room->title; }
                        auto p = MakeRecordingPath(PathFromUtf8(baseDir), roomId, name, curTitle);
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
                                creq.userAgent = kLiveUserAgent;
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

                    if (opts.mode == LiveRecordMode::Standard) {
                        FlvStreamWriter flv(openNext, onClosed, static_cast<int>(opts.cut), opts.cutAmount);
                        { std::lock_guard fl(room->flvMu); room->activeFlv = &flv; }
                        bool validStream = true;
                        HttpClient::StreamGet(req, [&](const uint8_t* data, size_t len, std::optional<int64_t>) -> bool {
                            if (room->stopRequested.load() || stopping_.load()) return false;
                            if (!flv.Feed(data, len)) {
                                validStream = false;
                                SetError("直播线路未返回有效数据，正在尝试备用线路。", roomId);
                                return false;
                            }
                            if (flv.HasValidHeader()) {
                                anyDataRecorded = true;
                                ClearRoomError(roomId);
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
                        { std::lock_guard fl(room->flvMu); room->activeFlv = nullptr; }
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
                                rawPath = openNext();
                                rawOut.open(rawPath, std::ios::binary | std::ios::trunc);
                                rawOut.write(reinterpret_cast<const char*>(headBuf.data()), static_cast<std::streamsize>(headBuf.size()));
                                rawBytes += headBuf.size();
                                headBuf.clear();
                                anyDataRecorded = true;
                                ClearRoomError(roomId);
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
    {
        std::lock_guard ml(room->metricsMu);
        room->networkMibps.reset();
        room->durationRatio.reset();
    }
    room->recording.store(false);
    AppendEvent({"ended", sessionId, roomId, UnixNowSeconds(), std::nullopt});

    if (!stopping_.load() && anyDataRecorded) {
        std::thread([this, sessionId, roomId, room] {
            ScheduleAutoMerge(sessionId, roomId, room, true);
        }).detach();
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
