#include "core/update_checker.hpp"
#include "core/app_settings.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <windows.h>
#include <json.hpp>
#include <array>
#include <regex>
#include <set>
#include <stdexcept>

namespace bili {

namespace {

constexpr const char* kApiUrl = "https://api.github.com/repos/LycheeMiku/BiliDesktop/releases?per_page=100";
const char* kMirrors[] = {
    "https://gh.dpik.top",
    "https://gh-proxy.com",
    "https://hk.gh-proxy.com",
    "https://edgeone.gh-proxy.com",
};

bool IsAllowedRedirectHost(std::string_view host) {
    static const char* allowed[] = {
        "api.github.com", "gh.dpik.top", "gh-proxy.com",
        "hk.gh-proxy.com", "edgeone.gh-proxy.com",
        "hk.gh-proxy.org", "edgeone.gh-proxy.org",
    };
    for (const char* a : allowed) {
        if (EqualsIgnoreCaseAscii(host, a)) return true;
    }
    return false;
}

struct ReleaseVersion {
    std::array<int, 4> core{0, 0, 0, 0};
    int stage = 3; // 0=alpha/preview, 1=beta, 2=rc, 3=stable
    int seq = 0;

    static bool TryParse(const std::string& text, ReleaseVersion& out) {
        std::string t = Trim(text);
        if (t.empty() || t.size() > 100) return false;
        static const std::regex re(
            R"(^v?(?:(\d+(?:\.\d+){0,3})(?:[-._]?(alpha|beta|preview|rc)(?:[.-]?(\d+))?)?|(alpha|beta|preview|rc)(?:[.-]?(\d+))?)(?:\+[0-9a-z.-]+)?$)",
            std::regex::icase);
        std::smatch m;
        if (!std::regex_match(t, m, re)) return false;

        out = ReleaseVersion{};
        std::string coreStr = m[1].str();
        std::string stageStr = m[2].matched ? m[2].str() : m[4].str();
        std::string seqStr = m[3].matched ? m[3].str() : m[5].str();

        auto parts = Split(coreStr, '.', true);
        if (parts.size() > 4) return false;
        for (size_t i = 0; i < parts.size(); ++i) {
            try { out.core[i] = std::stoi(parts[i]); } catch (...) { return false; }
        }
        std::string stLow = ToLowerAscii(stageStr);
        if (stLow == "alpha" || stLow == "preview") out.stage = 0;
        else if (stLow == "beta") out.stage = 1;
        else if (stLow == "rc") out.stage = 2;
        else if (stLow.empty()) out.stage = 3;
        else return false;

        if (!seqStr.empty()) {
            try { out.seq = std::stoi(seqStr); } catch (...) { return false; }
        }
        if (parts.empty() && stLow == "beta") out.core[1] = out.seq;
        return true;
    }

    int Compare(const ReleaseVersion& o) const {
        for (int i = 0; i < 4; ++i) {
            if (core[i] != o.core[i]) return core[i] < o.core[i] ? -1 : 1;
        }
        if (stage != o.stage) return stage < o.stage ? -1 : 1;
        if (seq != o.seq) return seq < o.seq ? -1 : 1;
        return 0;
    }
};

std::string FetchReleaseJson(const std::string& startUrl, const std::atomic<bool>* cancel) {
    std::string uri = startUrl;
    for (int redirects = 0; redirects <= 3; ++redirects) {
        HttpRequest req;
        req.url = uri;
        req.userAgent = std::string("BiliDesktop-UpdateChecker/") + kAppVersion;
        req.extraHeaders.emplace_back("Accept", "application/vnd.github+json");
        req.followRedirects = false;
        req.connectTimeoutMs = 12000;
        req.receiveTimeoutMs = 12000;
        req.maxBodyBytes = 2 * 1024 * 1024;
        auto resp = HttpClient::Send(req, cancel);
        if (resp.statusCode == 301 || resp.statusCode == 302 || resp.statusCode == 303 || resp.statusCode == 307 || resp.statusCode == 308) {
            if (resp.location.empty() || redirects == 3) throw std::runtime_error("Invalid update redirect.");
            std::string target = HttpClient::ResolveRelativeUrl(uri, resp.location);
            auto parsed = HttpClient::ParseUrl(target);
            if (!parsed || parsed->scheme != "https" || !parsed->isDefaultPort || parsed->hasUserInfo || !IsAllowedRedirectHost(parsed->host)) {
                throw std::runtime_error("Invalid update redirect.");
            }
            uri = target;
            continue;
        }
        if (resp.statusCode < 200 || resp.statusCode >= 300) {
            throw std::runtime_error("HTTP " + std::to_string(resp.statusCode));
        }
        return resp.body;
    }
    throw std::runtime_error("Too many update redirects.");
}

} // namespace

std::string AvailableRelease::GithubUrl() const {
    return "https://github.com/LycheeMiku/BiliDesktop/releases/tag/" + UrlEncode(version);
}

std::string AvailableRelease::AlternateUrl() {
    return "https://openlist.20070831.xyz/biliDown%20Releases";
}

bool UpdateChecker::IsMainlandTimeZone(std::string_view id) {
    static const char* zones[] = {
        "China Standard Time", "Xinjiang Standard Time", "Asia/Shanghai", "Asia/Chongqing",
        "Asia/Chungking", "Asia/Harbin", "Asia/Urumqi", "Asia/Kashgar",
    };
    for (const char* z : zones) {
        if (EqualsIgnoreCaseAscii(id, z)) return true;
    }
    return false;
}

std::string UpdateChecker::CurrentTimeZoneId() {
    DYNAMIC_TIME_ZONE_INFORMATION dtzi{};
    if (GetDynamicTimeZoneInformation(&dtzi) != TIME_ZONE_ID_INVALID) {
        if (dtzi.TimeZoneKeyName[0] != L'\0') return ToUtf8(dtzi.TimeZoneKeyName);
        if (dtzi.StandardName[0] != L'\0') return ToUtf8(dtzi.StandardName);
    }
    return {};
}

std::vector<std::string> UpdateChecker::Sources(std::string_view zoneId) {
    std::vector<std::string> out = {kApiUrl};
    if (IsMainlandTimeZone(zoneId)) {
        for (const char* m : kMirrors) out.push_back(std::string(m) + "/" + kApiUrl);
    }
    return out;
}

std::optional<AvailableRelease> UpdateChecker::ParseReleases(const std::string& jsonText, const std::string& currentVersion) {
    auto arr = nlohmann::json::parse(jsonText);
    if (!arr.is_array()) throw std::runtime_error("Invalid release list.");
    ReleaseVersion current;
    if (!ReleaseVersion::TryParse(currentVersion, current)) throw std::runtime_error("Invalid current version.");

    std::optional<AvailableRelease> best;
    std::optional<ReleaseVersion> bestVer;
    int published = 0, recognized = 0;

    for (const auto& item : arr) {
        if (!item.is_object() || !item.contains("draft") || !item["draft"].is_boolean()) {
            throw std::runtime_error("Invalid release entry.");
        }
        if (item["draft"].get<bool>()) continue;
        ++published;
        if (!item.contains("tag_name") || !item["tag_name"].is_string()) {
            throw std::runtime_error("Invalid release version.");
        }
        std::string tag = item["tag_name"].get<std::string>();
        ReleaseVersion v;
        if (!ReleaseVersion::TryParse(tag, v)) continue;
        ++recognized;
        if (!item.contains("published_at") || !item["published_at"].is_string()) {
            throw std::runtime_error("Invalid release date.");
        }
        auto ts = ParseIsoTimestamp(item["published_at"].get<std::string>());
        if (!ts) throw std::runtime_error("Invalid release date.");
        std::string notes = (item.contains("body") && item["body"].is_string()) ? item["body"].get<std::string>() : "";
        if (v.Compare(current) > 0 && (!bestVer || v.Compare(*bestVer) > 0)) {
            best = AvailableRelease{tag, *ts, notes};
            bestVer = v;
        }
    }
    if (published > 0 && recognized == 0) throw std::runtime_error("Unrecognized release versions.");
    return best;
}

std::optional<AvailableRelease> UpdateChecker::Check(const std::string& zoneId, const std::atomic<bool>* cancel) {
    for (const auto& src : Sources(zoneId)) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        try {
            return ParseReleases(FetchReleaseJson(src, cancel), kAppVersion);
        } catch (...) {
            if (cancel && cancel->load()) throw;
        }
    }
    throw std::runtime_error("更新检查失败，请检查网络连接后重试。");
}

} // namespace bili
