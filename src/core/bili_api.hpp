#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace bili {

class BiliSessionExpiredException : public std::runtime_error {
public:
    BiliSessionExpiredException() : std::runtime_error("未登录或 Cookie 已失效") {}
};

struct VideoPage {
    int64_t cid = 0;
    std::string label;
    std::optional<std::string> bvid;
    std::optional<int64_t> episodeId;
    std::optional<int64_t> courseAid;
    bool available = true;
    bool checkPaidPreview = false;
    std::optional<double> durationSeconds;
};

struct VideoInfo {
    std::string bvid;
    std::string title;
    std::string owner;
    std::string coverUrl;
    std::vector<VideoPage> pages;
    std::optional<int64_t> ownerId;
    std::optional<int64_t> collectionId;
    std::optional<std::string> collectionTitle;
    std::optional<int> collectionNumber;
    std::optional<std::string> collectionItemTitle;
};

struct CollectionVideo {
    std::string bvid;
    std::string title;
    std::optional<std::string> collectionTitle;
    std::optional<int> collectionNumber;
};

struct AccountInfo {
    int64_t mid = 0;
    std::string name;
};

struct FavoriteFolder {
    int64_t id = 0;
    std::string title;
    int count = 0;
    std::string Label() const { return title + " · " + std::to_string(count); }
};

struct FavoriteContents {
    std::vector<CollectionVideo> videos;
    int invalid = 0;
    int unsupported = 0;
};

struct LegacySegment {
    std::string url;
    std::vector<std::string> backupUrls;
    std::vector<std::string> AllUrls() const;
};

struct VideoStream {
    int quality = 0;
    std::string codec;
    int64_t bandwidth = 0;
    std::string url;
    std::vector<std::string> backupUrls;
    std::vector<LegacySegment> legacySegments;

    std::string Label() const;
    std::vector<std::string> AllUrls() const;
};

struct AudioStream {
    int quality = 0;
    std::string codec;
    int64_t bandwidth = 0;
    std::string url;
    std::vector<std::string> backupUrls;
    std::vector<LegacySegment> legacySegments;

    std::string Label() const;
    std::vector<std::string> AllUrls() const;
};

struct MediaStreams {
    std::vector<VideoStream> video;
    std::vector<AudioStream> audio;
    bool isPreview = false;
};

struct QrLogin {
    std::string url;
    std::string key;
};

struct QrPoll {
    int code = 0;
    std::optional<std::string> cookie;
    std::optional<int64_t> expiresUnix;
};

struct SearchVideo {
    std::string bvid;
    std::string title;
    std::string author;
    std::string duration;
    int64_t publishUnix = 0;
    std::string description;
    std::string tags;
    std::string coverUrl;
    std::optional<int64_t> views;
    std::optional<int64_t> authorId;
};

struct VideoSearchPage {
    int page = 1;
    int pageCount = 0;
    std::vector<SearchVideo> items;
};

struct SearchVideoDetails {
    std::string title;
    std::string author;
    std::string bvid;
    std::string description;
    std::string category;
    std::optional<int64_t> publishUnix;
    std::optional<int64_t> durationSeconds;
    std::optional<int64_t> views;
    std::optional<int64_t> likes;
    std::optional<int64_t> coins;
    std::optional<int64_t> favorites;
    std::optional<int64_t> replies;
    std::optional<int64_t> danmaku;
    std::optional<int64_t> shares;
    std::optional<int64_t> authorId;
};

namespace StreamLabels {
std::string Video(int quality);
std::string Audio(int quality);
}

class BiliApi {
public:
    BiliApi() = default;

    std::string UserAgent() const;
    int64_t SessionVersion() const { return sessionVersion_.load(); }
    std::string RecorderCookie() const;

    void SetCookie(const std::string& value);
    void SetUserAgent(const std::string& value);

    AccountInfo GetAccountInfo(const std::optional<std::string>& cookieOverride = std::nullopt, const std::atomic<bool>* cancel = nullptr);
    std::vector<FavoriteFolder> GetFavoriteFolders();
    std::vector<FavoriteFolder> GetCollectedFavoriteFolders();
    FavoriteContents GetFavoriteContents(int64_t folderId, const std::function<void(int)>& progress = nullptr, const std::atomic<bool>* cancel = nullptr);

    QrLogin CreateQrLogin();
    QrPoll PollQrLogin(const std::string& key, const std::atomic<bool>* cancel = nullptr);

    std::string ResolveVideoLink(const std::string& input);
    VideoInfo GetCourse(const std::string& input);
    VideoInfo GetPgc(const std::string& input);
    VideoInfo GetVideo(const std::string& input, const std::atomic<bool>* cancel = nullptr);
    std::vector<CollectionVideo> GetCollection(int64_t mid, int64_t seasonId, const std::function<void(int)>& progress = nullptr);
    std::vector<CollectionVideo> GetUploaderVideos(int64_t mid, const std::function<void(int)>& progress = nullptr, const std::atomic<bool>* cancel = nullptr);

    VideoSearchPage SearchVideos(const std::string& keyword, int page, const std::string& order, const std::atomic<bool>* cancel = nullptr);
    SearchVideoDetails GetSearchVideoDetails(const std::string& input, const std::atomic<bool>* cancel = nullptr);
    std::vector<uint8_t> GetCoverPreview(const std::string& input, const std::atomic<bool>* cancel = nullptr);

    MediaStreams GetStreamsForPage(const std::string& bvid, const VideoPage& page, const std::atomic<bool>* cancel = nullptr);
    MediaStreams GetStreams(const std::string& bvid, int64_t cid, std::optional<int64_t> episodeId = std::nullopt, std::optional<int64_t> courseAid = std::nullopt, const std::atomic<bool>* cancel = nullptr);
    std::optional<int64_t> ProbeMediaSize(const std::vector<std::string>& urls, const std::atomic<bool>* cancel = nullptr);

    // Static parsers & WBI signer
    static std::string ExtractBvid(const std::string& input);
    static bool TryParseAvid(const std::string& input, int64_t& aid);
    static int RequestedPage(const std::string& input, int pageCount);
    static bool TryParseCollectionLink(const std::string& input, int64_t& mid, int64_t& collectionId);
    static bool TryParseUploader(const std::string& input, int64_t& mid);
    static bool TryParsePgc(const std::string& input, std::string& kind, int64_t& id);
    static bool TryParseCourse(const std::string& input, std::string& kind, int64_t& id);
    static std::string SignWbi(const std::map<std::string, std::string>& values, const std::string& key, int64_t timestamp);

private:
    std::string WithDeviceCookieLocked(const std::string& value) const;
    void EnsureDevice(const std::atomic<bool>* cancel = nullptr, const std::optional<std::string>& cookieOverride = std::nullopt);
    void InvalidateWbiKey();
    void WaitApiPace(const std::atomic<bool>* cancel);
    void RecordRateLimitBackoff(int64_t delayMs);
    void RecordApiSuccess();
    std::string SignQuery(const std::map<std::string, std::string>& values, const std::atomic<bool>* cancel = nullptr);
    std::string GetJsonBody(const std::string& url, bool allowAnonymousNav = false, const std::string& referer = "https://www.bilibili.com/",
                            const std::string& rootProperty = "data", const std::atomic<bool>* cancel = nullptr,
                            const std::optional<std::string>& cookieOverride = std::nullopt, bool checkAccount = false);
    std::string GetWbiJsonBody(const std::string& baseUrl, const std::map<std::string, std::string>& params,
                               const std::string& referer = "https://www.bilibili.com/",
                               const std::string& rootProperty = "data", const std::atomic<bool>* cancel = nullptr);

    mutable std::mutex stateMutex_;
    std::mutex wbiMutex_;
    std::mutex apiPaceMutex_;
    int64_t nextApiAllowedMs_ = 0;
    int64_t cooldownUntilMs_ = 0;
    int consecutiveRateLimits_ = 0;
    std::string userAgent_ = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
    std::string cookie_;
    std::string guestBuvid_;
    std::string wbiKey_;
    int64_t wbiExpires_ = 0;
    int64_t wbiSession_ = -1;
    std::atomic<int64_t> sessionVersion_{0};
};

} // namespace bili
