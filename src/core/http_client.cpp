#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <windows.h>
#include <winhttp.h>
#include <cstdio>
#include <ctime>
#include <map>
#include <mutex>
#include <stdexcept>

namespace bili {

namespace {

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET v) : h(v) {}
    ~WinHttpHandle() { if (h) WinHttpCloseHandle(h); }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return h; }
};

bool IsLoopbackHost(const std::string& host) {
    auto low = ToLowerAscii(host);
    return low == "127.0.0.1" || low == "localhost" || low == "::1" || low == "[::1]";
}

HINTERNET AcquireSharedSession(const std::wstring& ua, bool noProxy) {
    struct SessionPool {
        std::mutex mu;
        std::map<std::pair<std::wstring, bool>, HINTERNET> handles;
        ~SessionPool() {
            for (auto& [k, h] : handles) {
                if (h) WinHttpCloseHandle(h);
            }
        }
    };
    static SessionPool pool;
    std::lock_guard lock(pool.mu);
    auto key = std::make_pair(ua, noProxy);
    auto it = pool.handles.find(key);
    if (it != pool.handles.end() && it->second) return it->second;

    DWORD accessType = noProxy ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    HINTERNET h = WinHttpOpen(ua.c_str(), accessType, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h && !noProxy) {
        h = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!h) return nullptr;
    DWORD maxConns = 64;
    WinHttpSetOption(h, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &maxConns, sizeof(maxConns));
    if (pool.handles.size() < 16) {
        pool.handles.emplace(std::move(key), h);
    }
    return h;
}

std::string QueryHeaderString(HINTERNET hRequest, DWORD infoLevel, DWORD* index = WINHTTP_NO_HEADER_INDEX) {
    DWORD size = 0;
    if (!WinHttpQueryHeaders(hRequest, infoLevel, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, index)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return {};
    }
    if (size == 0) return {};
    std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
    if (!WinHttpQueryHeaders(hRequest, infoLevel, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &size, index)) {
        return {};
    }
    buf.resize(size / sizeof(wchar_t));
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    return ToUtf8(buf);
}

std::optional<int64_t> ParseHttpDateUtc(const std::string& dateStr) {
    // Format: "Wed, 21 Oct 2026 07:28:00 GMT" or "Wed, 21-Oct-2026 07:28:00 GMT"
    std::string s = Trim(dateStr);
    size_t comma = s.find(',');
    if (comma != std::string::npos) s = Trim(s.substr(comma + 1));
    int day = 0, year = 0, hour = 0, min = 0, sec = 0;
    char monStr[16]{};
    if (std::sscanf(s.c_str(), "%d %3[A-Za-z] %d %d:%d:%d", &day, monStr, &year, &hour, &min, &sec) != 6 &&
        std::sscanf(s.c_str(), "%d-%3[A-Za-z]-%d %d:%d:%d", &day, monStr, &year, &hour, &min, &sec) != 6) {
        return std::nullopt;
    }
    static const char* months[] = {"jan","feb","mar","apr","may","jun","jul","aug","sep","oct","nov","dec"};
    std::string mLow = ToLowerAscii(monStr);
    int mon = -1;
    for (int i = 0; i < 12; ++i) {
        if (mLow == months[i]) { mon = i; break; }
    }
    if (mon < 0) return std::nullopt;
    if (year < 100) year += (year >= 70 ? 1900 : 2000);
    std::tm tmUtc{};
    tmUtc.tm_year = year - 1900;
    tmUtc.tm_mon = mon;
    tmUtc.tm_mday = day;
    tmUtc.tm_hour = hour;
    tmUtc.tm_min = min;
    tmUtc.tm_sec = sec;
    std::time_t t = _mkgmtime(&tmUtc);
    if (t == -1) return std::nullopt;
    return static_cast<int64_t>(t);
}

} // namespace

std::optional<ParsedUrl> HttpClient::ParseUrl(const std::string& url) {
    std::wstring w = ToWide(Trim(url));
    if (w.empty()) return std::nullopt;
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUserNameLength = static_cast<DWORD>(-1);
    uc.dwPasswordLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(w.c_str(), static_cast<DWORD>(w.size()), 0, &uc)) {
        return std::nullopt;
    }
    ParsedUrl out;
    out.scheme = ToLowerAscii(ToUtf8(std::wstring_view(uc.lpszScheme, uc.dwSchemeLength)));
    out.host = ToUtf8(std::wstring_view(uc.lpszHostName, uc.dwHostNameLength));
    out.port = uc.nPort;
    out.hasUserInfo = (uc.dwUserNameLength > 0 || uc.dwPasswordLength > 0);
    out.isDefaultPort = (out.scheme == "https" && out.port == 443) || (out.scheme == "http" && out.port == 80);
    out.path = ToUtf8(std::wstring_view(uc.lpszUrlPath, uc.dwUrlPathLength));
    if (out.path.empty()) out.path = "/";
    out.query = ToUtf8(std::wstring_view(uc.lpszExtraInfo, uc.dwExtraInfoLength));
    return out;
}

std::string HttpClient::ResolveRelativeUrl(const std::string& baseUrl, const std::string& relative) {
    std::string rel = Trim(relative);
    if (StartsWith(rel, "http://") || StartsWith(rel, "https://")) return rel;
    auto base = ParseUrl(baseUrl);
    if (!base) return rel;
    if (StartsWith(rel, "//")) return base->scheme + ":" + rel;
    std::string origin = base->scheme + "://" + base->host;
    if (!base->isDefaultPort) origin += ":" + std::to_string(base->port);
    if (!rel.empty() && rel[0] == '/') return origin + rel;
    auto slash = base->path.rfind('/');
    std::string dir = (slash == std::string::npos) ? "/" : base->path.substr(0, slash + 1);
    return origin + dir + rel;
}

HttpResponse HttpClient::Send(const HttpRequest& req, const std::atomic<bool>* cancel) {
    auto parsed = ParseUrl(req.url);
    if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https")) {
        throw std::runtime_error("URL 无效。");
    }
    if (cancel && cancel->load()) throw std::runtime_error("已取消");

    std::wstring ua = ToWide(req.userAgent.empty() ? "BiliDesktop/1.0.2" : req.userAgent);
    bool noProxy = req.bypassProxy || IsLoopbackHost(parsed->host);
    HINTERNET hSession = AcquireSharedSession(ua, noProxy);
    if (!hSession) throw std::runtime_error("WinHttpOpen failed");

    WinHttpHandle hConnect(WinHttpConnect(hSession, ToWide(parsed->host).c_str(), static_cast<INTERNET_PORT>(parsed->port), 0));
    if (!hConnect) throw std::runtime_error("WinHttpConnect failed");

    std::wstring pathAndQuery = ToWide(parsed->path + parsed->query);
    DWORD flags = (parsed->scheme == "https") ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle hRequest(WinHttpOpenRequest(hConnect, ToWide(req.method).c_str(), pathAndQuery.c_str(),
                                              nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!hRequest) throw std::runtime_error("WinHttpOpenRequest failed");

    WinHttpSetTimeouts(hRequest, req.connectTimeoutMs, req.connectTimeoutMs, req.receiveTimeoutMs, req.receiveTimeoutMs);

    DWORD disableFeatures = WINHTTP_DISABLE_COOKIES;
    if (!req.followRedirects) disableFeatures |= WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_DISABLE_FEATURE, &disableFeatures, sizeof(disableFeatures));

    if (req.autoDecompress) {
        DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
    }

    std::wstring headers;
    if (!req.referer.empty()) headers += L"Referer: " + ToWide(req.referer) + L"\r\n";
    if (!req.cookie.empty()) headers += L"Cookie: " + ToWide(req.cookie) + L"\r\n";
    if (!req.contentType.empty()) headers += L"Content-Type: " + ToWide(req.contentType) + L"\r\n";
    for (const auto& [k, v] : req.extraHeaders) {
        headers += ToWide(k) + L": " + ToWide(v) + L"\r\n";
    }
    if (!headers.empty()) {
        WinHttpAddRequestHeaders(hRequest, headers.c_str(), static_cast<DWORD>(headers.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (cancel && cancel->load()) throw std::runtime_error("已取消");
    BOOL sent = WinHttpSendRequest(
        hRequest,
        WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        req.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(req.body.data()),
        static_cast<DWORD>(req.body.size()),
        static_cast<DWORD>(req.body.size()),
        0);
    if (!sent) {
        DWORD err = GetLastError();
        if (err == ERROR_WINHTTP_TIMEOUT) throw std::runtime_error("请求哔哩哔哩接口超时，请检查网络后重试。");
        throw std::runtime_error("网络请求失败 (WinHTTP " + std::to_string(err) + ")");
    }
    if (!WinHttpReceiveResponse(hRequest, nullptr)) {
        DWORD err = GetLastError();
        if (err == ERROR_WINHTTP_TIMEOUT) throw std::runtime_error("请求哔哩哔哩接口超时，请检查网络后重试。");
        throw std::runtime_error("读取响应失败 (WinHTTP " + std::to_string(err) + ")");
    }

    HttpResponse resp;
    DWORD status = 0, cbStatus = sizeof(status);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &cbStatus, WINHTTP_NO_HEADER_INDEX);
    resp.statusCode = static_cast<int>(status);
    resp.location = QueryHeaderString(hRequest, WINHTTP_QUERY_LOCATION);
    resp.contentRange = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_RANGE);

    auto clStr = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_LENGTH);
    if (!clStr.empty()) {
        try { resp.contentLength = std::stoll(clStr); } catch (...) {}
    }
    if (resp.contentLength && static_cast<size_t>(*resp.contentLength) > req.maxBodyBytes) {
        throw std::runtime_error("响应体积超出限制。");
    }

    DWORD cookieIdx = 0;
    for (;;) {
        auto sc = QueryHeaderString(hRequest, WINHTTP_QUERY_SET_COOKIE, &cookieIdx);
        if (sc.empty()) break;
        resp.setCookies.push_back(std::move(sc));
    }

    if (req.method != "HEAD") {
        std::vector<char> chunk(16384);
        for (;;) {
            if (cancel && cancel->load()) throw std::runtime_error("已取消");
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail)) break;
            if (avail == 0) break;
            if (chunk.size() < avail) chunk.resize(std::min<size_t>(avail, 65536));
            DWORD toRead = static_cast<DWORD>(std::min<size_t>(avail, chunk.size()));
            DWORD read = 0;
            if (!WinHttpReadData(hRequest, chunk.data(), toRead, &read) || read == 0) break;
            if (resp.body.size() + read > req.maxBodyBytes) {
                throw std::runtime_error("响应体积超出限制。");
            }
            resp.body.append(chunk.data(), read);
        }
    }
    return resp;
}

int HttpClient::StreamGet(
    const HttpRequest& req,
    const std::function<bool(const uint8_t*, size_t, std::optional<int64_t>)>& onChunk,
    const std::atomic<bool>* cancel,
    std::optional<int64_t>* outContentLength,
    std::string* outLocation,
    std::string* outContentRange) {
    auto parsed = ParseUrl(req.url);
    if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https")) {
        throw std::runtime_error("URL 无效。");
    }
    if (cancel && cancel->load()) throw std::runtime_error("已取消");

    std::wstring ua = ToWide(req.userAgent.empty() ? "BiliDesktop/1.0.2" : req.userAgent);
    bool noProxy = req.bypassProxy || IsLoopbackHost(parsed->host);
    WinHttpHandle ownedSession;
    HINTERNET hSession = nullptr;
    if (req.useSharedSession) {
        hSession = AcquireSharedSession(ua, noProxy);
    } else {
        DWORD accessType = noProxy ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
        ownedSession.h = WinHttpOpen(ua.c_str(), accessType, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!ownedSession.h && !noProxy) {
            ownedSession.h = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        }
        hSession = ownedSession.h;
    }
    if (!hSession) throw std::runtime_error("WinHttpOpen failed");

    WinHttpHandle hConnect(WinHttpConnect(hSession, ToWide(parsed->host).c_str(), static_cast<INTERNET_PORT>(parsed->port), 0));
    if (!hConnect) throw std::runtime_error("WinHttpConnect failed");

    std::wstring pathAndQuery = ToWide(parsed->path + parsed->query);
    DWORD flags = (parsed->scheme == "https") ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle hRequest(WinHttpOpenRequest(hConnect, L"GET", pathAndQuery.c_str(),
                                              nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!hRequest) throw std::runtime_error("WinHttpOpenRequest failed");

    WinHttpSetTimeouts(hRequest, req.connectTimeoutMs, req.connectTimeoutMs, req.receiveTimeoutMs, req.receiveTimeoutMs);

    DWORD disableFeatures = WINHTTP_DISABLE_COOKIES;
    if (!req.followRedirects) disableFeatures |= WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_DISABLE_FEATURE, &disableFeatures, sizeof(disableFeatures));
    if (req.autoDecompress) {
        DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
    }

    std::wstring headers;
    if (!req.referer.empty()) headers += L"Referer: " + ToWide(req.referer) + L"\r\n";
    if (!req.cookie.empty()) headers += L"Cookie: " + ToWide(req.cookie) + L"\r\n";
    for (const auto& [k, v] : req.extraHeaders) headers += ToWide(k) + L": " + ToWide(v) + L"\r\n";
    if (!headers.empty()) {
        WinHttpAddRequestHeaders(hRequest, headers.c_str(), static_cast<DWORD>(headers.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (cancel && cancel->load()) throw std::runtime_error("已取消");
    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr)) {
        DWORD err = GetLastError();
        if (err == ERROR_WINHTTP_TIMEOUT) throw std::runtime_error("直播线路连接超时或未返回数据");
        throw std::runtime_error("流连接失败 (WinHTTP " + std::to_string(err) + ")");
    }

    DWORD status = 0, cbStatus = sizeof(status);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &cbStatus, WINHTTP_NO_HEADER_INDEX);
    if (outLocation) *outLocation = QueryHeaderString(hRequest, WINHTTP_QUERY_LOCATION);
    if (outContentRange) *outContentRange = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_RANGE);

    std::optional<int64_t> contentLen;
    auto clStr = QueryHeaderString(hRequest, WINHTTP_QUERY_CONTENT_LENGTH);
    if (!clStr.empty()) {
        try { contentLen = std::stoll(clStr); } catch (...) {}
    }
    if (outContentLength) *outContentLength = contentLen;

    if (status < 200 || status >= 300) return static_cast<int>(status);

    std::vector<uint8_t> buf(65536);
    for (;;) {
        if (cancel && cancel->load()) break;
        DWORD read = 0;
        if (!WinHttpReadData(hRequest, buf.data(), static_cast<DWORD>(buf.size()), &read)) {
            DWORD err = GetLastError();
            if (err == ERROR_WINHTTP_TIMEOUT) throw std::runtime_error("直播线路连接超时或未返回数据");
            break;
        }
        if (read == 0) break;
        if (!onChunk(buf.data(), read, contentLen)) break;
    }
    return static_cast<int>(status);
}

std::pair<std::string, std::optional<int64_t>> HttpClient::ParseBiliSetCookies(const std::vector<std::string>& setCookieHeaders) {
    std::map<std::string, std::string> cookies;
    std::optional<int64_t> sessExpires;
    for (const auto& header : setCookieHeaders) {
        auto parts = Split(header, ';', true);
        if (parts.empty()) continue;
        auto eq = parts[0].find('=');
        if (eq == std::string::npos) continue;
        std::string name = Trim(parts[0].substr(0, eq));
        std::string val = Trim(parts[0].substr(eq + 1));
        if (name.empty()) continue;
        cookies[name] = val;
        if (name == "SESSDATA") {
            for (size_t i = 1; i < parts.size(); ++i) {
                auto attr = Trim(parts[i]);
                auto aeq = attr.find('=');
                if (aeq == std::string::npos) continue;
                auto k = ToLowerAscii(Trim(attr.substr(0, aeq)));
                auto v = Trim(attr.substr(aeq + 1));
                if (k == "max-age") {
                    try { sessExpires = UnixNowSeconds() + std::stoll(v); } catch (...) {}
                } else if (k == "expires" && !sessExpires.has_value()) {
                    sessExpires = ParseHttpDateUtc(v);
                }
            }
        }
    }
    std::string joined;
    for (const auto& [k, v] : cookies) {
        if (!joined.empty()) joined += "; ";
        joined += k + "=" + v;
    }
    return {joined, sessExpires};
}

} // namespace bili
