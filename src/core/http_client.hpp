#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bili {

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::string userAgent;
    std::string referer;
    std::string cookie;
    std::string body;
    std::string contentType;
    std::vector<std::pair<std::string, std::string>> extraHeaders;
    bool followRedirects = false;
    bool autoDecompress = true;
    bool bypassProxy = false;
    bool useSharedSession = true;
    int connectTimeoutMs = 15000;
    int receiveTimeoutMs = 20000;
    size_t maxBodyBytes = 16 * 1024 * 1024;
};

struct HttpResponse {
    int statusCode = 0;
    std::string body;
    std::string location;
    std::vector<std::string> setCookies;
    std::optional<int64_t> contentLength;
    std::string contentRange;
};

struct ParsedUrl {
    std::string scheme;
    std::string host;
    int port = 0;
    bool isDefaultPort = true;
    bool hasUserInfo = false;
    std::string path;
    std::string query;
};

class HttpClient {
public:
    static std::optional<ParsedUrl> ParseUrl(const std::string& url);
    static std::string ResolveRelativeUrl(const std::string& baseUrl, const std::string& relative);

    static HttpResponse Send(const HttpRequest& req, const std::atomic<bool>* cancel = nullptr);

    // Streaming download to callback; returns HTTP status code. Callback returns false to abort.
    static int StreamGet(
        const HttpRequest& req,
        const std::function<bool(const uint8_t* data, size_t len, std::optional<int64_t> contentLength)>& onChunk,
        const std::atomic<bool>* cancel = nullptr,
        std::optional<int64_t>* outContentLength = nullptr,
        std::string* outLocation = nullptr,
        std::string* outContentRange = nullptr);

    // Parse Set-Cookie headers for Bilibili QR login -> cookie header & SESSDATA expiry unix seconds
    static std::pair<std::string, std::optional<int64_t>> ParseBiliSetCookies(const std::vector<std::string>& setCookieHeaders);
};

} // namespace bili
