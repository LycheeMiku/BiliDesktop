#include "core/bili_api.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <json.hpp>
#include <algorithm>
#include <cmath>
#include <regex>
#include <set>
#include <thread>

namespace bili {

namespace {

constexpr int kMixinTable[64] = {
    46,47,18,2,53,8,23,32,15,50,10,31,58,3,45,35,27,43,5,49,33,9,42,19,29,28,14,39,12,38,41,13,
    37,48,7,16,24,55,40,61,26,17,0,1,60,51,30,4,22,25,54,21,56,59,6,63,57,62,11,36,20,34,44,52
};

bool HasDeviceCookie(const std::string& value) {
    for (const auto& part : Split(value, ';', true)) {
        auto t = Trim(part);
        if (t.size() >= 7 && EqualsIgnoreCaseAscii(std::string_view(t).substr(0, 7), "buvid3=")) return true;
    }
    return false;
}

bool IsValidBvid(const std::string& s) {
    if (s.size() != 12 || s[0] != 'B' || s[1] != 'V') return false;
    for (size_t i = 2; i < 12; ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
    }
    return true;
}

std::string JsonStr(const nlohmann::json& obj, const char* key, const std::string& fallback = "") {
    if (obj.is_object() && obj.contains(key) && obj[key].is_string()) return obj[key].get<std::string>();
    return fallback;
}

int64_t JsonInt64(const nlohmann::json& obj, const char* key, int64_t fallback = 0) {
    if (!obj.is_object() || !obj.contains(key)) return fallback;
    const auto& v = obj[key];
    if (v.is_number_integer()) return v.get<int64_t>();
    if (v.is_number_float()) return static_cast<int64_t>(v.get<double>());
    return fallback;
}

std::optional<int64_t> NonNegativeNumber(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object() || !obj.contains(key)) return std::nullopt;
    const auto& v = obj[key];
    if (v.is_number_integer()) {
        int64_t n = v.get<int64_t>();
        return n >= 0 ? std::optional<int64_t>(n) : std::nullopt;
    }
    if (v.is_string()) {
        try {
            int64_t n = std::stoll(v.get<std::string>());
            return n >= 0 ? std::optional<int64_t>(n) : std::nullopt;
        } catch (...) {}
    }
    return std::nullopt;
}

bool JsonFlag(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object() || !obj.contains(key)) return false;
    const auto& v = obj[key];
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number_integer()) return v.get<int64_t>() != 0;
    return false;
}

std::vector<std::string> DedupUrls(const std::string& first, const std::vector<std::string>& backups) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    if (!first.empty() && seen.insert(first).second) out.push_back(first);
    for (const auto& b : backups) {
        if (!b.empty() && seen.insert(b).second) out.push_back(b);
    }
    return out;
}

void SleepCancelable(int ms, const std::atomic<bool>* cancel) {
    int elapsed = 0;
    while (elapsed < ms) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        int step = std::min(50, ms - elapsed);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        elapsed += step;
    }
}

} // namespace

namespace StreamLabels {
std::string Video(int quality) {
    switch (quality) {
        case 16: return "360P";
        case 32: return "480P";
        case 64: return "720P";
        case 74: return "720P60";
        case 80: return "1080P";
        case 100: return "1080P AI";
        case 112: return "1080P+";
        case 116: return "1080P60";
        case 120: return "4K";
        case 125: return "HDR";
        case 126: return "Dolby Vision";
        case 127: return "8K";
        case 129: return "HDR Vivid";
        default: return "Q" + std::to_string(quality);
    }
}
std::string Audio(int quality) {
    switch (quality) {
        case 30216: return "64K";
        case 30232: return "132K";
        case 30280: return "192K";
        case 30250: return "Dolby Atmos";
        case 30251: return "Hi-Res";
        default: return "A" + std::to_string(quality);
    }
}
} // namespace StreamLabels

std::vector<std::string> LegacySegment::AllUrls() const { return DedupUrls(url, backupUrls); }
std::string VideoStream::Label() const { return StreamLabels::Video(quality) + " · " + codec + " · " + std::to_string(bandwidth / 1000) + " kbps"; }
std::vector<std::string> VideoStream::AllUrls() const { return DedupUrls(url, backupUrls); }
std::string AudioStream::Label() const { return StreamLabels::Audio(quality) + " · " + codec + " · " + std::to_string(bandwidth / 1000) + " kbps"; }
std::vector<std::string> AudioStream::AllUrls() const { return DedupUrls(url, backupUrls); }

std::string BiliApi::UserAgent() const {
    std::lock_guard lock(stateMutex_);
    return userAgent_;
}

std::string BiliApi::WithDeviceCookieLocked(const std::string& value) const {
    if (!guestBuvid_.empty() && !HasDeviceCookie(value)) {
        return value.empty() ? ("buvid3=" + guestBuvid_) : (value + "; buvid3=" + guestBuvid_);
    }
    return value;
}

std::string BiliApi::RecorderCookie() const {
    std::lock_guard lock(stateMutex_);
    return WithDeviceCookieLocked(cookie_);
}

void BiliApi::SetCookie(const std::string& value) {
    if (value.find('\r') != std::string::npos || value.find('\n') != std::string::npos) {
        throw std::invalid_argument("Cookie 必须为单行。");
    }
    {
        std::lock_guard lock(stateMutex_);
        cookie_ = Trim(value);
        wbiKey_.clear();
    }
    sessionVersion_.fetch_add(1);
}

void BiliApi::SetUserAgent(const std::string& value) {
    std::string trimmed = Trim(value);
    if (trimmed.empty()) throw std::invalid_argument("User-Agent 不能为空，且只能包含单行可打印 ASCII 字符。");
    for (unsigned char c : trimmed) {
        if (c < 32 || c > 126) throw std::invalid_argument("User-Agent 不能为空，且只能包含单行可打印 ASCII 字符。");
    }
    std::lock_guard lock(stateMutex_);
    userAgent_ = trimmed;
}

void BiliApi::InvalidateWbiKey() {
    std::lock_guard lock(stateMutex_);
    wbiKey_.clear();
}

void BiliApi::WaitApiPace(const std::atomic<bool>* cancel) {
    constexpr int64_t kMinGapMs = 180;
    for (;;) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        int64_t waitMs = 0;
        {
            std::lock_guard lock(apiPaceMutex_);
            int64_t now = UnixNowMillis();
            int64_t earliest = std::max(nextApiAllowedMs_, cooldownUntilMs_);
            if (now >= earliest) {
                int64_t gap = kMinGapMs + static_cast<int64_t>(std::min(consecutiveRateLimits_, 4)) * 150;
                nextApiAllowedMs_ = now + gap;
                return;
            }
            waitMs = earliest - now;
        }
        SleepCancelable(static_cast<int>(std::min<int64_t>(waitMs, 250)), cancel);
    }
}

void BiliApi::RecordRateLimitBackoff(int64_t delayMs) {
    std::lock_guard lock(apiPaceMutex_);
    if (consecutiveRateLimits_ < 6) ++consecutiveRateLimits_;
    int64_t target = UnixNowMillis() + delayMs;
    if (target > cooldownUntilMs_) cooldownUntilMs_ = target;
}

void BiliApi::RecordApiSuccess() {
    std::lock_guard lock(apiPaceMutex_);
    if (consecutiveRateLimits_ > 0) --consecutiveRateLimits_;
}

std::string BiliApi::GetJsonBody(const std::string& url, bool allowAnonymousNav, const std::string& referer,
                                 const std::string& rootProperty, const std::atomic<bool>* cancel,
                                 const std::optional<std::string>& cookieOverride, bool checkAccount) {
    constexpr int kMaxAttempts = 5;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        WaitApiPace(cancel);
        HttpRequest req;
        req.url = url;
        req.referer = referer;
        {
            std::lock_guard lock(stateMutex_);
            req.userAgent = userAgent_;
            req.cookie = WithDeviceCookieLocked(cookieOverride.value_or(cookie_));
        }

        HttpResponse resp;
        try {
            resp = HttpClient::Send(req, cancel);
        } catch (const std::exception&) {
            if (cancel && cancel->load()) throw;
            if (attempt + 1 >= kMaxAttempts) throw;
            int64_t delayMs = std::min<int64_t>(10000, 600LL << attempt) + (UnixNowMillis() % 300);
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }

        if (resp.statusCode == 412 || resp.statusCode == 429) {
            if (resp.statusCode == 412) InvalidateWbiKey();
            int64_t delayMs = std::min<int64_t>(30000, 2000LL << std::min(attempt, 3)) + (UnixNowMillis() % 600);
            RecordRateLimitBackoff(delayMs);
            if (attempt + 1 >= kMaxAttempts) {
                if (resp.statusCode == 412) throw std::runtime_error("请求被平台拦截（HTTP 412）；请检查网络或登录状态后重试。");
                throw std::runtime_error("HTTP 429");
            }
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }
        if (resp.statusCode == 408 || (resp.statusCode >= 500 && resp.statusCode <= 599)) {
            if (attempt + 1 >= kMaxAttempts) throw std::runtime_error("HTTP " + std::to_string(resp.statusCode));
            int64_t delayMs = std::min<int64_t>(10000, 600LL << attempt) + (UnixNowMillis() % 300);
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }
        if (resp.statusCode < 200 || resp.statusCode >= 300) {
            throw std::runtime_error("HTTP " + std::to_string(resp.statusCode));
        }

        nlohmann::json root;
        try {
            root = nlohmann::json::parse(resp.body);
        } catch (const std::exception&) {
            if (attempt + 1 >= kMaxAttempts) throw std::runtime_error("接口返回的数据格式无效。");
            int64_t delayMs = std::min<int64_t>(8000, 600LL << attempt);
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }

        int code = root.at("code").get<int>();
        if (checkAccount && code == -101) throw BiliSessionExpiredException();
        if (code == -352 || code == -412 || code == -509 || code == -799) {
            if (code == -352 || code == -412) InvalidateWbiKey();
            int64_t delayMs = std::min<int64_t>(30000, 2000LL << std::min(attempt, 3)) + (UnixNowMillis() % 600);
            RecordRateLimitBackoff(delayMs);
            if (attempt + 1 >= kMaxAttempts) {
                std::string msg = root.contains("message") && root["message"].is_string() ? root["message"].get<std::string>() : "未知错误";
                throw std::runtime_error("接口错误 " + std::to_string(code) + "：" + msg);
            }
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }
        if (code != 0 && !(allowAnonymousNav && code == -101)) {
            std::string msg = root.contains("message") && root["message"].is_string() ? root["message"].get<std::string>() : "未知错误";
            throw std::runtime_error("接口错误 " + std::to_string(code) + "：" + msg);
        }
        if (!root.contains(rootProperty)) throw std::runtime_error("响应缺少数据字段。");
        RecordApiSuccess();
        return root[rootProperty].dump();
    }
    throw std::runtime_error("请求失败。");
}

std::string BiliApi::GetWbiJsonBody(const std::string& baseUrl, const std::map<std::string, std::string>& params,
                                    const std::string& referer, const std::string& rootProperty,
                                    const std::atomic<bool>* cancel) {
    constexpr int kMaxAttempts = 5;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        std::string query = SignQuery(params, cancel);
        WaitApiPace(cancel);
        HttpRequest req;
        req.url = baseUrl + query;
        req.referer = referer;
        {
            std::lock_guard lock(stateMutex_);
            req.userAgent = userAgent_;
            req.cookie = WithDeviceCookieLocked(cookie_);
        }

        HttpResponse resp;
        try {
            resp = HttpClient::Send(req, cancel);
        } catch (const std::exception&) {
            if (cancel && cancel->load()) throw;
            if (attempt + 1 >= kMaxAttempts) throw;
            int64_t delayMs = std::min<int64_t>(10000, 600LL << attempt) + (UnixNowMillis() % 300);
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }

        if (resp.statusCode == 412 || resp.statusCode == 429) {
            if (resp.statusCode == 412) InvalidateWbiKey();
            int64_t delayMs = std::min<int64_t>(30000, 2000LL << std::min(attempt, 3)) + (UnixNowMillis() % 600);
            RecordRateLimitBackoff(delayMs);
            if (attempt + 1 >= kMaxAttempts) {
                if (resp.statusCode == 412) throw std::runtime_error("请求被平台拦截（HTTP 412）；请检查网络或登录状态后重试。");
                throw std::runtime_error("HTTP 429");
            }
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }
        if (resp.statusCode == 408 || (resp.statusCode >= 500 && resp.statusCode <= 599)) {
            if (attempt + 1 >= kMaxAttempts) throw std::runtime_error("HTTP " + std::to_string(resp.statusCode));
            int64_t delayMs = std::min<int64_t>(10000, 600LL << attempt) + (UnixNowMillis() % 300);
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }
        if (resp.statusCode < 200 || resp.statusCode >= 300) {
            throw std::runtime_error("HTTP " + std::to_string(resp.statusCode));
        }

        nlohmann::json root;
        try {
            root = nlohmann::json::parse(resp.body);
        } catch (const std::exception&) {
            if (attempt + 1 >= kMaxAttempts) throw std::runtime_error("接口返回的数据格式无效。");
            int64_t delayMs = std::min<int64_t>(8000, 600LL << attempt);
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }

        int code = root.at("code").get<int>();
        if (code == -352 || code == -403 || code == -412 || code == -509 || code == -799) {
            if (code == -352 || code == -403 || code == -412) InvalidateWbiKey();
            int64_t delayMs = std::min<int64_t>(30000, 2000LL << std::min(attempt, 3)) + (UnixNowMillis() % 600);
            RecordRateLimitBackoff(delayMs);
            if (attempt + 1 >= kMaxAttempts) {
                std::string msg = root.contains("message") && root["message"].is_string() ? root["message"].get<std::string>() : "未知错误";
                throw std::runtime_error("接口错误 " + std::to_string(code) + "：" + msg);
            }
            SleepCancelable(static_cast<int>(delayMs), cancel);
            continue;
        }
        if (code != 0) {
            std::string msg = root.contains("message") && root["message"].is_string() ? root["message"].get<std::string>() : "未知错误";
            throw std::runtime_error("接口错误 " + std::to_string(code) + "：" + msg);
        }
        if (!root.contains(rootProperty)) throw std::runtime_error("响应缺少数据字段。");
        RecordApiSuccess();
        return root[rootProperty].dump();
    }
    throw std::runtime_error("请求失败。");
}

void BiliApi::EnsureDevice(const std::atomic<bool>* cancel, const std::optional<std::string>& cookieOverride) {
    {
        std::lock_guard lock(stateMutex_);
        const std::string& c = cookieOverride.has_value() ? *cookieOverride : cookie_;
        if (!guestBuvid_.empty() || HasDeviceCookie(c)) return;
    }
    auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/x/frontend/finger/spi", false, "https://www.bilibili.com/", "data", cancel, cookieOverride));
    std::string candidate = JsonStr(data, "b_3");
    if (candidate.empty()) throw std::runtime_error("平台返回的设备标识无效。");
    for (unsigned char ch : candidate) {
        if (ch < 33 || ch > 126 || ch == ';' || ch == ',') throw std::runtime_error("平台返回的设备标识无效。");
    }
    std::lock_guard lock(stateMutex_);
    guestBuvid_ = candidate;
}

std::string BiliApi::SignWbi(const std::map<std::string, std::string>& values, const std::string& key, int64_t timestamp) {
    std::map<std::string, std::string> params = values;
    params["wts"] = std::to_string(timestamp);
    std::string query;
    for (const auto& [k, v] : params) {
        std::string filtered;
        filtered.reserve(v.size());
        for (char c : v) {
            if (c != '!' && c != '\'' && c != '(' && c != ')' && c != '*') filtered.push_back(c);
        }
        if (!query.empty()) query.push_back('&');
        query += UrlEncode(k) + "=" + UrlEncode(filtered);
    }
    std::string toHash = query + key;
    std::string sig = Md5HexLower(toHash.data(), toHash.size());
    return query + "&w_rid=" + sig;
}

std::string BiliApi::SignQuery(const std::map<std::string, std::string>& values, const std::atomic<bool>* cancel) {
    std::string key;
    {
        std::lock_guard lock(stateMutex_);
        if (!wbiKey_.empty() && wbiSession_ == SessionVersion() && UnixNowSeconds() < wbiExpires_) {
            key = wbiKey_;
        }
    }
    if (key.empty()) {
        std::lock_guard wbiLock(wbiMutex_);
        {
            std::lock_guard lock(stateMutex_);
            if (!wbiKey_.empty() && wbiSession_ == SessionVersion() && UnixNowSeconds() < wbiExpires_) {
                key = wbiKey_;
            }
        }
        if (key.empty()) {
            int64_t session = SessionVersion();
            auto nav = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/x/web-interface/nav", true, "https://www.bilibili.com/", "data", cancel));
            const auto& wbi = nav.at("wbi_img");
            auto stem = [&](const char* name) {
                auto u = HttpClient::ParseUrl(wbi.at(name).get<std::string>());
                if (!u) return std::string{};
                auto slash = u->path.rfind('/');
                std::string fn = (slash == std::string::npos) ? u->path : u->path.substr(slash + 1);
                auto dot = fn.rfind('.');
                return (dot == std::string::npos) ? fn : fn.substr(0, dot);
            };
            std::string raw = stem("img_url") + stem("sub_url");
            if (raw.size() < 64) throw std::runtime_error("WBI 密钥无效");
            key.resize(32);
            for (int i = 0; i < 32; ++i) key[i] = raw[kMixinTable[i]];
            if (SessionVersion() != session) throw std::runtime_error("登录会话已变化，请重新查询。");
            std::lock_guard lock(stateMutex_);
            wbiKey_ = key;
            wbiExpires_ = UnixNowSeconds() + 6 * 3600;
            wbiSession_ = session;
        }
    }
    return SignWbi(values, key, UnixNowSeconds());
}

AccountInfo BiliApi::GetAccountInfo(const std::optional<std::string>& cookieOverride, const std::atomic<bool>* cancel) {
    if (cookieOverride && (cookieOverride->find('\r') != std::string::npos || cookieOverride->find('\n') != std::string::npos)) {
        throw std::invalid_argument("Cookie 必须为单行。");
    }
    EnsureDevice(cancel, cookieOverride);
    auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/x/web-interface/nav", false, "https://www.bilibili.com/", "data", cancel, cookieOverride, true));
    if (!JsonFlag(data, "isLogin")) throw BiliSessionExpiredException();
    int64_t mid = JsonInt64(data, "mid");
    if (mid <= 0) throw std::runtime_error("未获取到登录账号 UID。");
    return {mid, JsonStr(data, "uname", "已登录")};
}

std::vector<FavoriteFolder> BiliApi::GetFavoriteFolders() {
    auto acc = GetAccountInfo();
    auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/x/v3/fav/folder/created/list-all?up_mid=" + std::to_string(acc.mid) + "&type=0"));
    if (!data.is_object()) throw std::runtime_error("收藏夹列表不可访问。");
    int count = static_cast<int>(JsonInt64(data, "count"));
    if (!data.contains("list") || data["list"].is_null()) {
        if (count > 0) throw std::runtime_error("收藏夹列表不完整，请重试。");
        return {};
    }
    if (!data["list"].is_array()) throw std::runtime_error("收藏夹列表格式无效。");
    std::vector<FavoriteFolder> folders;
    for (const auto& f : data["list"]) {
        folders.push_back({JsonInt64(f, "id"), JsonStr(f, "title"), static_cast<int>(JsonInt64(f, "media_count"))});
    }
    if (static_cast<int>(folders.size()) < count) throw std::runtime_error("收藏夹列表不完整，请重试。");
    return folders;
}

std::vector<FavoriteFolder> BiliApi::GetCollectedFavoriteFolders() {
    int64_t session = SessionVersion();
    auto acc = GetAccountInfo();
    std::vector<FavoriteFolder> result;
    std::set<int64_t> seen;
    int observed = 0;
    for (int page = 1; page <= 1000; ++page) {
        if (SessionVersion() != session) throw std::runtime_error("登录会话已变化，请重新读取收藏夹。");
        auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/x/v3/fav/folder/collected/list?up_mid=" + std::to_string(acc.mid) + "&pn=" + std::to_string(page) + "&ps=20"));
        if (SessionVersion() != session) throw std::runtime_error("登录会话已变化，请重新读取收藏夹。");
        if (!data.is_object() || !data.contains("count")) throw std::runtime_error("收藏夹列表格式无效。");
        int count = static_cast<int>(JsonInt64(data, "count", -1));
        if (count < 0) throw std::runtime_error("收藏夹列表格式无效。");
        if (!data.contains("list") || data["list"].is_null()) {
            if (observed < count) throw std::runtime_error("收藏夹列表不完整，请重试。");
            return result;
        }
        if (!data["list"].is_array()) throw std::runtime_error("收藏夹列表格式无效。");
        int received = 0;
        for (const auto& item : data["list"]) {
            ++received;
            ++observed;
            int64_t id = JsonInt64(item, "id");
            if (id <= 0 || !seen.insert(id).second) throw std::runtime_error("收藏夹列表不完整，请重试。");
            if (JsonInt64(item, "state", 0) != 0) continue;
            result.push_back({id, JsonStr(item, "title"), static_cast<int>(JsonInt64(item, "media_count"))});
        }
        if (observed >= count) return result;
        if (received == 0) throw std::runtime_error("收藏夹列表不完整，请重试。");
        SleepCancelable(200, nullptr);
    }
    throw std::runtime_error("收藏夹列表不完整，请重试。");
}

FavoriteContents BiliApi::GetFavoriteContents(int64_t folderId, const std::function<void(int)>& progress, const std::atomic<bool>* cancel) {
    if (folderId <= 0) throw std::invalid_argument("收藏夹标识无效。");
    FavoriteContents out;
    std::set<std::string> seen;
    int observed = 0;
    std::optional<int> expected;
    for (int page = 1; page <= 1000; ++page) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/x/v3/fav/resource/list?media_id=" + std::to_string(folderId) + "&pn=" + std::to_string(page) + "&ps=20&order=mtime&type=0&platform=web", false, "https://www.bilibili.com/", "data", cancel));
        if (!data.is_object()) throw std::runtime_error("收藏夹不可访问。");
        if (data.contains("info") && data["info"].is_object() && data["info"].contains("media_count")) {
            expected = static_cast<int>(JsonInt64(data["info"], "media_count"));
        }
        int received = 0;
        if (data.contains("medias") && data["medias"].is_array()) {
            for (const auto& item : data["medias"]) {
                ++received;
                int kind = static_cast<int>(JsonInt64(item, "type"));
                if (kind != 2) { ++out.unsupported; continue; }
                int attr = static_cast<int>(JsonInt64(item, "attr"));
                std::string bvid = JsonStr(item, "bvid");
                if (bvid.empty()) bvid = JsonStr(item, "bv_id");
                if (attr == 1 || attr == 9 || !IsValidBvid(bvid)) { ++out.invalid; continue; }
                if (seen.insert(bvid).second) out.videos.push_back({bvid, JsonStr(item, "title", bvid)});
            }
        } else if (data.contains("medias") && !data["medias"].is_null()) {
            throw std::runtime_error("收藏夹内容格式无效。");
        }
        observed += received;
        if (progress) progress(observed);
        bool hasMore = JsonFlag(data, "has_more");
        if (!hasMore) {
            if (expected && observed < *expected) throw std::runtime_error("收藏夹返回的条目数不足，无法确认完整列表，请重试。");
            return out;
        }
        if (received == 0) throw std::runtime_error("收藏夹分页提前结束，无法确认完整列表。");
        SleepCancelable(200, cancel);
    }
    throw std::runtime_error("收藏夹超过当前分页上限，未读取完整列表。");
}

QrLogin BiliApi::CreateQrLogin() {
    auto data = nlohmann::json::parse(GetJsonBody("https://passport.bilibili.com/x/passport-login/web/qrcode/generate", false, "https://www.bilibili.com/", "data", nullptr, std::string("")));
    return {data.at("url").get<std::string>(), data.at("qrcode_key").get<std::string>()};
}

QrPoll BiliApi::PollQrLogin(const std::string& key, const std::atomic<bool>* cancel) {
    HttpRequest req;
    req.url = "https://passport.bilibili.com/x/passport-login/web/qrcode/poll?qrcode_key=" + UrlEncode(key);
    req.userAgent = UserAgent();
    auto resp = HttpClient::Send(req, cancel);
    if (resp.statusCode == 412) throw std::runtime_error("请求被平台拦截（HTTP 412）。");
    if (resp.statusCode < 200 || resp.statusCode >= 300) throw std::runtime_error("HTTP " + std::to_string(resp.statusCode));
    auto root = nlohmann::json::parse(resp.body);
    if (root.at("code").get<int>() != 0) throw std::runtime_error("扫码登录接口返回错误。");
    int code = root.at("data").at("code").get<int>();
    if (code != 0) return {code, std::nullopt, std::nullopt};
    auto [cookieHeader, expires] = HttpClient::ParseBiliSetCookies(resp.setCookies);
    bool hasSess = false;
    for (const auto& c : Split(cookieHeader, ';', true)) {
        if (StartsWith(Trim(c), "SESSDATA=")) { hasSess = true; break; }
    }
    if (!hasSess) throw std::runtime_error("登录成功，但未收到有效的登录 Cookie。");
    return {code, cookieHeader, expires};
}

std::string BiliApi::ExtractBvid(const std::string& input) {
    static const std::regex re(R"((?:^|[^A-Za-z0-9])(BV[0-9A-Za-z]{10})(?:$|[^A-Za-z0-9]))", std::regex::icase);
    std::smatch m;
    if (!std::regex_search(input, m, re)) throw std::invalid_argument("请输入包含 BV 号的视频链接或 BV 号。");
    return "BV" + m[1].str().substr(2);
}

std::string BiliApi::ResolveVideoLink(const std::string& rawInput) {
    std::string input = Trim(rawInput);
    if (StartsWith(ToLowerAscii(input), "b23.tv/")) input = "https://" + input;
    auto parsed = HttpClient::ParseUrl(input);
    if (!parsed || !EqualsIgnoreCaseAscii(parsed->host, "b23.tv")) return input;

    std::set<std::string> visited;
    std::string current = input;
    for (int i = 0; i < 5; ++i) {
        auto u = HttpClient::ParseUrl(current);
        if (!u || u->scheme != "https" || !u->isDefaultPort || u->hasUserInfo || !EqualsIgnoreCaseAscii(u->host, "b23.tv")) {
            throw std::runtime_error("短链接跳转地址不受支持。");
        }
        if (!visited.insert(ToLowerAscii(current)).second) throw std::runtime_error("短链接跳转循环。");
        HttpRequest req;
        req.url = current;
        req.userAgent = UserAgent();
        req.followRedirects = false;
        auto resp = HttpClient::Send(req);
        if (!(resp.statusCode == 301 || resp.statusCode == 302 || resp.statusCode == 303 || resp.statusCode == 307 || resp.statusCode == 308) || resp.location.empty()) {
            throw std::runtime_error("短链接没有返回受支持的跳转地址。");
        }
        std::string nextUrl = HttpClient::ResolveRelativeUrl(current, resp.location);
        auto nu = HttpClient::ParseUrl(nextUrl);
        if (!nu || nu->scheme != "https" || !nu->isDefaultPort || nu->hasUserInfo) {
            throw std::runtime_error("短链接跳转地址不受支持。");
        }
        if (EqualsIgnoreCaseAscii(nu->host, "b23.tv")) { current = nextUrl; continue; }
        if (EqualsIgnoreCaseAscii(nu->host, "www.bilibili.com")) return nextUrl;
        if (EqualsIgnoreCaseAscii(nu->host, "m.bilibili.com")) {
            return "https://www.bilibili.com" + nu->path + nu->query;
        }
        throw std::runtime_error("短链接跳转地址不受支持。");
    }
    throw std::runtime_error("短链接跳转次数过多。");
}

bool BiliApi::TryParseAvid(const std::string& rawInput, int64_t& aid) {
    aid = 0;
    std::string input = Trim(rawInput);
    if (auto u = HttpClient::ParseUrl(input)) {
        if (u->scheme != "https" || !u->isDefaultPort || u->hasUserInfo ||
            !(EqualsIgnoreCaseAscii(u->host, "www.bilibili.com") || EqualsIgnoreCaseAscii(u->host, "m.bilibili.com") || EqualsIgnoreCaseAscii(u->host, "bilibili.com"))) {
            return false;
        }
        auto parts = Split(u->path, '/', true);
        if (parts.size() != 2 || !EqualsIgnoreCaseAscii(parts[0], "video")) return false;
        input = parts[1];
    }
    static const std::regex re(R"(^av([0-9]+)$)", std::regex::icase);
    std::smatch m;
    if (!std::regex_match(input, m, re)) return false;
    try {
        aid = std::stoll(m[1].str());
        return aid > 0;
    } catch (...) { return false; }
}

int BiliApi::RequestedPage(const std::string& input, int pageCount) {
    if (pageCount <= 0) return 0;
    auto u = HttpClient::ParseUrl(Trim(input));
    if (!u || u->scheme != "https" ||
        !(EqualsIgnoreCaseAscii(u->host, "www.bilibili.com") || EqualsIgnoreCaseAscii(u->host, "m.bilibili.com"))) {
        return 0;
    }
    std::string q = u->query;
    if (!q.empty() && q[0] == '?') q.erase(0, 1);
    std::vector<std::string> pVals;
    for (const auto& part : Split(q, '&', true)) {
        if (StartsWith(part, "p=")) pVals.push_back(part.substr(2));
    }
    if (pVals.size() != 1) return 0;
    try {
        int page = std::stoi(pVals[0]);
        if (page >= 1 && page <= pageCount) return page - 1;
    } catch (...) {}
    return 0;
}

bool BiliApi::TryParseCollectionLink(const std::string& input, int64_t& mid, int64_t& collectionId) {
    mid = 0; collectionId = 0;
    auto u = HttpClient::ParseUrl(Trim(input));
    if (!u || u->scheme != "https" || !EqualsIgnoreCaseAscii(u->host, "space.bilibili.com")) return false;
    auto parts = Split(u->path, '/', true);
    if (parts.size() != 3 || parts[1] != "channel" || parts[2] != "collectiondetail") return false;
    try { mid = std::stoll(parts[0]); } catch (...) { return false; }
    if (mid <= 0) return false;
    std::string q = u->query;
    if (!q.empty() && q[0] == '?') q.erase(0, 1);
    std::vector<std::string> sids;
    for (const auto& part : Split(q, '&', true)) {
        if (StartsWith(part, "sid=")) sids.push_back(part.substr(4));
    }
    if (sids.size() != 1) return false;
    try { collectionId = std::stoll(sids[0]); return collectionId > 0; } catch (...) { return false; }
}

bool BiliApi::TryParseUploader(const std::string& rawInput, int64_t& mid) {
    mid = 0;
    std::string input = Trim(rawInput);
    if (!input.empty() && std::all_of(input.begin(), input.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) {
        try { mid = std::stoll(input); return mid > 0; } catch (...) { return false; }
    }
    auto u = HttpClient::ParseUrl(input);
    if (!u || u->scheme != "https" || !EqualsIgnoreCaseAscii(u->host, "space.bilibili.com")) return false;
    auto parts = Split(u->path, '/', true);
    if (parts.empty()) return false;
    try { mid = std::stoll(parts[0]); return mid > 0; } catch (...) { return false; }
}

bool BiliApi::TryParsePgc(const std::string& rawInput, std::string& kind, int64_t& id) {
    kind.clear(); id = 0;
    std::string input = Trim(rawInput);
    if (auto u = HttpClient::ParseUrl(input)) {
        if (u->scheme != "https" || !u->isDefaultPort || u->hasUserInfo ||
            !(EqualsIgnoreCaseAscii(u->host, "www.bilibili.com") || EqualsIgnoreCaseAscii(u->host, "m.bilibili.com") || EqualsIgnoreCaseAscii(u->host, "bilibili.com"))) {
            return false;
        }
        auto parts = Split(u->path, '/', true);
        if (parts.size() != 3 || parts[0] != "bangumi" || parts[1] != "play") return false;
        input = parts[2];
    }
    static const std::regex re(R"(^(ss|ep)([0-9]+)$)", std::regex::icase);
    std::smatch m;
    if (!std::regex_match(input, m, re)) return false;
    try {
        id = std::stoll(m[2].str());
        if (id <= 0) return false;
        kind = ToLowerAscii(m[1].str());
        return true;
    } catch (...) { return false; }
}

bool BiliApi::TryParseCourse(const std::string& input, std::string& kind, int64_t& id) {
    kind.clear(); id = 0;
    auto u = HttpClient::ParseUrl(Trim(input));
    if (!u || u->scheme != "https" || !u->isDefaultPort || u->hasUserInfo || !EqualsIgnoreCaseAscii(u->host, "www.bilibili.com")) return false;
    auto parts = Split(u->path, '/', true);
    if (parts.size() != 3 || parts[0] != "cheese" || parts[1] != "play") return false;
    static const std::regex re(R"(^(ss|ep)([0-9]+)$)", std::regex::icase);
    std::smatch m;
    if (!std::regex_match(parts[2], m, re)) return false;
    try {
        id = std::stoll(m[2].str());
        if (id <= 0) return false;
        kind = ToLowerAscii(m[1].str());
        return true;
    } catch (...) { return false; }
}

VideoInfo BiliApi::GetCourse(const std::string& input) {
    std::string kind; int64_t id = 0;
    if (!TryParseCourse(input, kind, id)) throw std::invalid_argument("请输入有效的课堂课程链接。");
    EnsureDevice();
    std::string key = (kind == "ss") ? "season_id" : "ep_id";
    auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/pugv/view/web/season?" + key + "=" + std::to_string(id)));
    int64_t seasonId = JsonInt64(data, "season_id");
    if (seasonId <= 0) throw std::runtime_error("课程标识无效。");

    std::vector<VideoPage> pages;
    std::set<int64_t> seen;
    auto addEpisodes = [&](const nlohmann::json& items) {
        if (!items.is_array()) throw std::runtime_error("课程分集列表格式无效。");
        for (const auto& ep : items) {
            int64_t eid = JsonInt64(ep, "id");
            int64_t cid = JsonInt64(ep, "cid");
            int64_t aid = JsonInt64(ep, "aid");
            if (eid <= 0 || !seen.insert(eid).second) throw std::runtime_error("课程分集列表不完整，请重试。");
            bool avail = (JsonInt64(ep, "status") == 1 && cid > 0 && aid > 0);
            std::string title = JsonStr(ep, "title");
            VideoPage p;
            p.cid = cid;
            p.label = (avail ? "" : "🔒 ") + title;
            p.episodeId = eid;
            p.courseAid = aid;
            p.available = avail;
            pages.push_back(std::move(p));
        }
    };

    if (!data.contains("episodes")) throw std::runtime_error("课程分集列表格式无效。");
    bool paginated = data.contains("episode_page") && data["episode_page"].is_object() && JsonFlag(data["episode_page"], "next");
    if (!paginated) {
        addEpisodes(data["episodes"]);
    } else {
        for (int page = 1; page <= 1000; ++page) {
            auto resp = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/pugv/view/web/ep/list?season_id=" + std::to_string(seasonId) + "&pn=" + std::to_string(page) + "&ps=50"));
            size_t before = pages.size();
            addEpisodes(resp.at("items"));
            if (!JsonFlag(resp.at("page"), "next")) break;
            if (pages.size() == before || page == 1000) throw std::runtime_error("课程分集列表不完整，请重试。");
            SleepCancelable(200, nullptr);
        }
    }
    if (pages.empty()) throw std::runtime_error("课程没有可解析的分集。");
    VideoInfo info;
    info.bvid = "course-ss" + std::to_string(seasonId);
    info.title = JsonStr(data, "title");
    info.coverUrl = JsonStr(data, "cover");
    if (data.contains("up_info") && data["up_info"].is_object()) info.owner = JsonStr(data["up_info"], "uname");
    info.pages = std::move(pages);
    return info;
}

VideoInfo BiliApi::GetPgc(const std::string& input) {
    std::string kind; int64_t id = 0;
    if (!TryParsePgc(input, kind, id)) throw std::invalid_argument("请输入有效的番剧 ss、ep 或链接。");
    EnsureDevice();
    std::string key = (kind == "ss") ? "season_id" : "ep_id";
    auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/pgc/view/web/season?" + key + "=" + std::to_string(id), false, "https://www.bilibili.com/", "result"));

    std::vector<VideoPage> pages;
    std::set<int64_t> seen;
    int unavailable = 0;
    auto addEps = [&](const nlohmann::json& eps, const std::string& prefix) {
        if (!eps.is_array()) return;
        for (const auto& ep : eps) {
            int64_t eid = JsonInt64(ep, "id");
            if (eid <= 0 || !seen.insert(eid).second) continue;
            int64_t cid = JsonInt64(ep, "cid");
            std::string bvid = JsonStr(ep, "bvid");
            if (cid <= 0 || !IsValidBvid(bvid)) { ++unavailable; continue; }
            VideoPage p;
            p.cid = cid;
            p.label = Trim(prefix + JsonStr(ep, "title") + " " + JsonStr(ep, "long_title"));
            p.bvid = bvid;
            p.episodeId = eid;
            pages.push_back(std::move(p));
        }
    };
    if (data.contains("episodes")) addEps(data["episodes"], "");
    if (data.contains("section") && data["section"].is_array()) {
        for (const auto& sec : data["section"]) {
            if (sec.contains("episodes")) addEps(sec["episodes"], JsonStr(sec, "title") + " · ");
        }
    }
    if (pages.empty()) throw std::runtime_error("没有可解析的剧集；内容可能尚未开放或不可访问。");
    VideoInfo info;
    info.bvid = *pages[0].bvid;
    info.title = JsonStr(data, "title", "番剧");
    if (unavailable > 0) info.title += "（" + std::to_string(unavailable) + " 集不可解析）";
    info.owner = "番剧";
    info.coverUrl = JsonStr(data, "cover");
    info.pages = std::move(pages);
    return info;
}

VideoInfo BiliApi::GetVideo(const std::string& input, const std::atomic<bool>* cancel) {
    int64_t aid = 0;
    bool isAvid = TryParseAvid(input, aid);
    std::string bvid = isAvid ? "" : ExtractBvid(input);
    EnsureDevice(cancel);
    std::string query = isAvid ? ("aid=" + std::to_string(aid)) : ("bvid=" + UrlEncode(bvid));
    auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/x/web-interface/view?" + query, false, "https://www.bilibili.com/", "data", cancel));
    if (isAvid) {
        bvid = JsonStr(data, "bvid");
        if (!IsValidBvid(bvid)) throw std::runtime_error("接口未返回有效的 BV 号。");
    }
    bool paid = data.contains("rights") && data["rights"].is_object() && JsonFlag(data["rights"], "ugc_pay");
    VideoInfo info;
    info.bvid = bvid;
    info.title = JsonStr(data, "title");
    info.coverUrl = JsonStr(data, "pic");
    if (data.contains("owner") && data["owner"].is_object()) {
        info.owner = JsonStr(data["owner"], "name");
        int64_t mid = JsonInt64(data["owner"], "mid");
        if (mid > 0) info.ownerId = mid;
    }
    for (const auto& p : data.at("pages")) {
        VideoPage vp;
        vp.cid = JsonInt64(p, "cid");
        vp.label = "P" + std::to_string(JsonInt64(p, "page")) + " · " + JsonStr(p, "part");
        vp.checkPaidPreview = paid;
        if (p.contains("duration") && p["duration"].is_number()) {
            double d = p["duration"].get<double>();
            if (std::isfinite(d) && d > 0) vp.durationSeconds = d;
        }
        info.pages.push_back(std::move(vp));
    }
    if (data.contains("ugc_season") && data["ugc_season"].is_object()) {
        const auto& season = data["ugc_season"];
        int64_t sid = JsonInt64(season, "id");
        if (sid > 0) info.collectionId = sid;
        if (season.contains("title") && season["title"].is_string()) info.collectionTitle = season["title"].get<std::string>();
        if (season.contains("sections") && season["sections"].is_array()) {
            int pos = 0;
            for (const auto& sec : season["sections"]) {
                if (!sec.is_object() || !sec.contains("episodes") || !sec["episodes"].is_array()) continue;
                for (const auto& ep : sec["episodes"]) {
                    ++pos;
                    if (EqualsIgnoreCaseAscii(JsonStr(ep, "bvid"), bvid)) {
                        info.collectionNumber = pos;
                        if (ep.contains("title") && ep["title"].is_string()) info.collectionItemTitle = ep["title"].get<std::string>();
                    }
                }
            }
        }
    }
    return info;
}

std::vector<CollectionVideo> BiliApi::GetCollection(int64_t mid, int64_t seasonId, const std::function<void(int)>& progress) {
    if (mid <= 0 || seasonId <= 0) throw std::invalid_argument("合集标识无效。");
    EnsureDevice();
    std::vector<CollectionVideo> items;
    std::set<std::string> seen;
    int observed = 0;
    std::optional<std::string> colTitle;
    for (int page = 1; page <= 1000; ++page) {
        auto data = nlohmann::json::parse(GetWbiJsonBody(
            "https://api.bilibili.com/x/polymer/web-space/seasons_archives_list?",
            {{"mid", std::to_string(mid)}, {"season_id", std::to_string(seasonId)}, {"page_num", std::to_string(page)}, {"page_size", "30"}}));
        if (!colTitle && data.contains("meta") && data["meta"].is_object()) {
            std::string raw = JsonStr(data["meta"], "name");
            if (!raw.empty()) {
                if (StartsWith(raw, "合集·")) raw = Trim(raw.substr(std::string("合集·").size()));
                colTitle = raw;
            }
        }
        int total = static_cast<int>(JsonInt64(data.at("page"), "total"));
        const auto& archives = data.at("archives");
        if (!archives.is_array()) throw std::runtime_error("合集列表格式无效。");
        int received = 0;
        for (const auto& item : archives) {
            ++received;
            std::string id = JsonStr(item, "bvid");
            if (!IsValidBvid(id)) throw std::runtime_error("合集包含无效视频标识。");
            if (seen.insert(id).second) {
                items.push_back({id, JsonStr(item, "title", id), colTitle, static_cast<int>(items.size()) + 1});
            }
        }
        observed += received;
        if (progress) progress(static_cast<int>(items.size()));
        if (static_cast<int64_t>(page) * 30 >= total) {
            if (observed < total) throw std::runtime_error("合集返回的条目数不足，请重试。");
            return items;
        }
        if (received == 0) throw std::runtime_error("合集分页提前结束，请重试。");
    }
    throw std::runtime_error("合集超过当前分页上限，未读取完整列表。");
}

std::vector<CollectionVideo> BiliApi::GetUploaderVideos(int64_t mid, const std::function<void(int)>& progress, const std::atomic<bool>* cancel) {
    if (mid <= 0) throw std::invalid_argument("UP 主 UID 无效。");
    int64_t session = SessionVersion();
    EnsureDevice(cancel);
    if (SessionVersion() != session) throw std::runtime_error("登录会话已变化，请重新查询。");
    std::vector<CollectionVideo> items;
    std::set<std::string> seen;
    int observed = 0;
    std::string ref = "https://space.bilibili.com/" + std::to_string(mid) + "/";
    for (int page = 1; page <= 1000; ++page) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        auto data = nlohmann::json::parse(GetWbiJsonBody(
            "https://api.bilibili.com/x/space/wbi/arc/search?",
            {{"mid", std::to_string(mid)}, {"pn", std::to_string(page)}, {"ps", "30"}, {"order", "pubdate"}, {"tid", "0"}},
            ref, "data", cancel));
        if (SessionVersion() != session) throw std::runtime_error("登录会话已变化，请重新查询。");
        int total = static_cast<int>(JsonInt64(data.at("page"), "count"));
        const auto& list = data.at("list").at("vlist");
        if (!list.is_array()) throw std::runtime_error("UP 主投稿列表格式无效。");
        int received = 0;
        for (const auto& item : list) {
            ++received;
            std::string id = JsonStr(item, "bvid");
            if (!IsValidBvid(id)) throw std::runtime_error("投稿列表包含无效视频标识。");
            if (seen.insert(id).second) items.push_back({id, JsonStr(item, "title", id)});
        }
        observed += received;
        if (progress) progress(static_cast<int>(items.size()));
        if (static_cast<int64_t>(page) * 30 >= total) {
            if (observed < total || static_cast<int>(items.size()) < total) {
                throw std::runtime_error("投稿列表有缺失或重复，无法确认已读取全部视频，请稍后重试。");
            }
            return items;
        }
        if (received == 0) throw std::runtime_error("投稿分页提前结束，无法确认完整列表。");
        SleepCancelable(200, cancel);
    }
    throw std::runtime_error("投稿数量超过当前分页上限，未读取完整列表。");
}

VideoSearchPage BiliApi::SearchVideos(const std::string& rawKeyword, int page, const std::string& order, const std::atomic<bool>* cancel) {
    std::string keyword = Trim(rawKeyword);
    if (keyword.empty() || keyword.size() > 600) throw std::invalid_argument("请输入 1 至 200 个字符的关键词。");
    if (page < 1 || page > 50) throw std::out_of_range("page");
    if (order != "totalrank" && order != "pubdate" && order != "click" && order != "stow") {
        throw std::invalid_argument("排序方式无效。");
    }
    EnsureDevice(cancel);
    auto data = nlohmann::json::parse(GetWbiJsonBody(
        "https://api.bilibili.com/x/web-interface/wbi/search/type?",
        {{"search_type", "video"}, {"keyword", keyword}, {"page", std::to_string(page)}, {"order", order}},
        "https://www.bilibili.com/", "data", cancel));
    int numPages = std::clamp(static_cast<int>(JsonInt64(data, "numPages")), 0, 50);
    VideoSearchPage out{page, numPages, {}};
    if (data.contains("result") && data["result"].is_array()) {
        for (const auto& item : data["result"]) {
            std::string id = JsonStr(item, "bvid");
            if (!IsValidBvid(id)) continue;
            SearchVideo sv;
            sv.bvid = id;
            sv.title = HtmlDecode(StripEmTags(JsonStr(item, "title")));
            sv.author = JsonStr(item, "author");
            sv.duration = JsonStr(item, "duration");
            sv.publishUnix = JsonInt64(item, "pubdate");
            sv.description = HtmlDecode(JsonStr(item, "description"));
            sv.tags = JsonStr(item, "tag");
            sv.coverUrl = JsonStr(item, "pic");
            sv.views = NonNegativeNumber(item, "play");
            sv.authorId = NonNegativeNumber(item, "mid");
            out.items.push_back(std::move(sv));
        }
    }
    return out;
}

SearchVideoDetails BiliApi::GetSearchVideoDetails(const std::string& input, const std::atomic<bool>* cancel) {
    std::string bvid = ExtractBvid(input);
    EnsureDevice(cancel);
    auto data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/x/web-interface/view?bvid=" + UrlEncode(bvid), false, "https://www.bilibili.com/", "data", cancel));
    const auto owner = data.contains("owner") && data["owner"].is_object() ? data["owner"] : nlohmann::json::object();
    const auto stat = data.contains("stat") && data["stat"].is_object() ? data["stat"] : nlohmann::json::object();
    SearchVideoDetails d;
    d.title = JsonStr(data, "title");
    d.author = JsonStr(owner, "name");
    d.bvid = bvid;
    d.description = JsonStr(data, "desc");
    d.category = JsonStr(data, "tname");
    d.publishUnix = NonNegativeNumber(data, "pubdate");
    d.durationSeconds = NonNegativeNumber(data, "duration");
    d.views = NonNegativeNumber(stat, "view");
    d.likes = NonNegativeNumber(stat, "like");
    d.coins = NonNegativeNumber(stat, "coin");
    d.favorites = NonNegativeNumber(stat, "favorite");
    d.replies = NonNegativeNumber(stat, "reply");
    d.danmaku = NonNegativeNumber(stat, "danmaku");
    d.shares = NonNegativeNumber(stat, "share");
    d.authorId = NonNegativeNumber(owner, "mid");
    return d;
}

std::vector<uint8_t> BiliApi::GetCoverPreview(const std::string& input, const std::atomic<bool>* cancel) {
    std::string url = StartsWith(input, "//") ? ("https:" + input) : input;
    auto u = HttpClient::ParseUrl(url);
    if (!u || u->hasUserInfo || (u->port != 80 && u->port != 443) || (u->scheme != "http" && u->scheme != "https")) {
        throw std::runtime_error("封面地址无效。");
    }
    std::string host = ToLowerAscii(u->host);
    bool allowed = (host == "hdslb.com" || EndsWith(host, ".hdslb.com") || host == "biliimg.com" || EndsWith(host, ".biliimg.com"));
    if (!allowed) throw std::runtime_error("封面地址无效。");
    if (u->scheme == "http") url = "https://" + u->host + u->path + u->query;

    HttpRequest req;
    req.url = url;
    req.userAgent = UserAgent();
    req.referer = "https://www.bilibili.com/";
    req.maxBodyBytes = 2 * 1024 * 1024;
    auto resp = HttpClient::Send(req, cancel);
    if (resp.statusCode < 200 || resp.statusCode >= 300) throw std::runtime_error("封面加载失败");
    return std::vector<uint8_t>(resp.body.begin(), resp.body.end());
}

MediaStreams BiliApi::GetStreamsForPage(const std::string& bvid, const VideoPage& page, const std::atomic<bool>* cancel) {
    if (!page.available) throw std::runtime_error("当前账号无权观看该课程分集。");
    std::string actualBvid = page.bvid.value_or(bvid);
    auto streams = GetStreams(actualBvid, page.cid, page.episodeId, page.courseAid, cancel);
    if (!page.checkPaidPreview || streams.isPreview) return streams;
    auto player = nlohmann::json::parse(GetWbiJsonBody(
        "https://api.bilibili.com/x/player/wbi/v2?",
        {{"bvid", actualBvid}, {"cid", std::to_string(page.cid)}},
        "https://www.bilibili.com/", "data", cancel));
    if (!player.contains("is_ugc_pay_preview") || !player["is_ugc_pay_preview"].is_boolean()) {
        throw std::runtime_error("无法确认付费视频是否为试看，请稍后重试。");
    }
    streams.isPreview = player["is_ugc_pay_preview"].get<bool>();
    return streams;
}

MediaStreams BiliApi::GetStreams(const std::string& bvid, int64_t cid, std::optional<int64_t> episodeId, std::optional<int64_t> courseAid, const std::atomic<bool>* cancel) {
    EnsureDevice(cancel);
    nlohmann::json data;
    if (courseAid.has_value()) {
        if (*courseAid <= 0 || !episodeId || *episodeId <= 0 || cid <= 0) throw std::invalid_argument("课程分集标识无效。");
        data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/pugv/player/web/playurl?avid=" + std::to_string(*courseAid) + "&ep_id=" + std::to_string(*episodeId) + "&cid=" + std::to_string(cid) + "&fnval=4048&fourk=1&qn=127", false, "https://www.bilibili.com/", "data", cancel));
    } else if (episodeId.has_value()) {
        data = nlohmann::json::parse(GetJsonBody("https://api.bilibili.com/pgc/player/web/playurl?ep_id=" + std::to_string(*episodeId) + "&cid=" + std::to_string(cid) + "&fnval=4048&fourk=1&qn=127", false, "https://www.bilibili.com/", "result", cancel));
    } else {
        data = nlohmann::json::parse(GetWbiJsonBody(
            "https://api.bilibili.com/x/player/wbi/playurl?",
            {{"bvid", bvid}, {"cid", std::to_string(cid)}, {"fnval", "4048"}, {"fourk", "1"}, {"qn", "127"}},
            "https://www.bilibili.com/", "data", cancel));
    }
    if (JsonFlag(data, "is_drm")) throw std::runtime_error("该内容使用当前版本不支持的 DRM 保护。");
    bool preview = JsonFlag(data, "is_preview");

    if (!data.contains("dash") || !data["dash"].is_object()) {
        if (courseAid.has_value() && data.contains("durl") && data["durl"].is_array() && !data["durl"].empty()) {
            throw std::runtime_error("当前课程返回的分段流格式暂不支持。");
        }
        if (data.contains("durl") && data["durl"].is_array() && !data["durl"].empty()) {
            std::vector<LegacySegment> parts;
            for (const auto& item : data["durl"]) {
                std::string u = JsonStr(item, "url");
                if (Trim(u).empty()) throw std::runtime_error("媒体流缺少下载地址。");
                std::vector<std::string> backups;
                if (item.contains("backup_url") && item["backup_url"].is_array()) {
                    for (const auto& b : item["backup_url"]) {
                        if (b.is_string() && !Trim(b.get<std::string>()).empty()) backups.push_back(b.get<std::string>());
                    }
                }
                parts.push_back({u, std::move(backups)});
            }
            int qn = static_cast<int>(JsonInt64(data, "quality"));
            MediaStreams ms;
            ms.isPreview = preview;
            ms.video.push_back({qn, "legacy", 0, parts[0].url, parts[0].backupUrls, parts});
            ms.audio.push_back({0, "legacy", 0, parts[0].url, parts[0].backupUrls, parts});
            return ms;
        }
        return {{}, {}, preview};
    }

    const auto& dash = data["dash"];
    auto baseUrl = [](const nlohmann::json& item) -> std::string {
        for (const char* k : {"baseUrl", "base_url"}) {
            std::string v = JsonStr(item, k);
            if (!Trim(v).empty()) return v;
        }
        throw std::runtime_error("媒体流缺少下载地址。");
    };
    auto backups = [](const nlohmann::json& item) -> std::vector<std::string> {
        std::vector<std::string> res;
        for (const char* k : {"backupUrl", "backup_url"}) {
            if (item.contains(k) && item[k].is_array()) {
                for (const auto& u : item[k]) {
                    if (u.is_string() && !Trim(u.get<std::string>()).empty()) res.push_back(u.get<std::string>());
                }
                return res;
            }
        }
        return res;
    };

    MediaStreams out;
    out.isPreview = preview;
    if (dash.contains("video") && dash["video"].is_array()) {
        for (const auto& v : dash["video"]) {
            out.video.push_back({
                static_cast<int>(JsonInt64(v, "id")),
                JsonStr(v, "codecs"),
                JsonInt64(v, "bandwidth"),
                baseUrl(v),
                backups(v),
                {}
            });
        }
    }
    auto pushAudio = [&](const nlohmann::json& a) {
        AudioStream as;
        as.quality = static_cast<int>(JsonInt64(a, "id"));
        as.codec = JsonStr(a, "codecs");
        as.bandwidth = JsonInt64(a, "bandwidth");
        as.url = baseUrl(a);
        as.backupUrls = backups(a);
        for (const auto& existing : out.audio) {
            if (existing.quality == as.quality && existing.codec == as.codec && existing.url == as.url) return;
        }
        out.audio.push_back(std::move(as));
    };
    if (dash.contains("audio") && dash["audio"].is_array()) {
        for (const auto& a : dash["audio"]) pushAudio(a);
    }
    if (dash.contains("dolby") && dash["dolby"].is_object() && dash["dolby"].contains("audio") && dash["dolby"]["audio"].is_array()) {
        for (const auto& a : dash["dolby"]["audio"]) pushAudio(a);
    }
    if (dash.contains("flac") && dash["flac"].is_object() && dash["flac"].contains("audio") && dash["flac"]["audio"].is_object()) {
        pushAudio(dash["flac"]["audio"]);
    }

    std::sort(out.video.begin(), out.video.end(), [](const VideoStream& a, const VideoStream& b) {
        if (a.quality != b.quality) return a.quality > b.quality;
        return a.bandwidth > b.bandwidth;
    });
    std::sort(out.audio.begin(), out.audio.end(), [](const AudioStream& a, const AudioStream& b) {
        return a.bandwidth > b.bandwidth;
    });
    return out;
}

std::optional<int64_t> BiliApi::ProbeMediaSize(const std::vector<std::string>& urls, const std::atomic<bool>* cancel) {
    for (const auto& url : urls) {
        if (cancel && cancel->load()) return std::nullopt;
        try {
            HttpRequest req;
            req.url = url;
            req.userAgent = UserAgent();
            req.referer = "https://www.bilibili.com/";
            req.extraHeaders.emplace_back("Range", "bytes=0-0");
            req.connectTimeoutMs = 8000;
            req.receiveTimeoutMs = 8000;
            req.maxBodyBytes = 4096;
            auto resp = HttpClient::Send(req, cancel);
            if (resp.statusCode == 206 && !resp.contentRange.empty()) {
                auto slash = resp.contentRange.rfind('/');
                if (slash != std::string::npos) {
                    int64_t total = std::stoll(resp.contentRange.substr(slash + 1));
                    if (total > 0) return total;
                }
            }
            if (resp.statusCode == 200 && resp.contentLength && *resp.contentLength > 0) {
                return *resp.contentLength;
            }
        } catch (...) {}
    }
    return std::nullopt;
}

} // namespace bili
