#include "core/audio_metadata.hpp"
#include "core/download_naming.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <stdexcept>

namespace bili {

std::optional<AudioMetadata> AudioMetadataOptions::ForVideo(
    const VideoInfo& video,
    const VideoPage* page,
    std::optional<int> collectionNumber,
    const std::optional<std::string>& collectionTitle,
    const std::optional<std::string>& collectionItemTitle) const {
    bool multipart = DownloadNaming::NeedsFolder(video);
    std::optional<int> number;
    if (multipart && page) {
        for (size_t i = 0; i < video.pages.size(); ++i) {
            if (video.pages[i].cid == page->cid) {
                number = static_cast<int>(i) + 1;
                break;
            }
        }
    } else if (collectionNumber && *collectionNumber > 0) {
        number = *collectionNumber;
    } else if (video.collectionNumber && *video.collectionNumber > 0) {
        number = *video.collectionNumber;
    }

    if (!Enabled() && !number.has_value()) return std::nullopt;

    std::string trackTitle = DownloadNaming::AudioTitle(video, page, collectionItemTitle);
    if (title && Trim(trackTitle).empty()) {
        throw std::runtime_error("无法获取视频标题，不能写入歌曲名。");
    }
    if (artist && (!video.ownerId || *video.ownerId <= 0 || Trim(video.owner).empty())) {
        throw std::runtime_error("无法获取 UP 主名称，不能写入歌手元数据。");
    }

    std::optional<std::string> cover;
    if (embedCover) {
        std::string raw = StartsWith(video.coverUrl, "//") ? ("https:" + video.coverUrl) : video.coverUrl;
        auto u = HttpClient::ParseUrl(raw);
        if (!u || (u->scheme != "http" && u->scheme != "https") || u->hasUserInfo) {
            throw std::runtime_error("无法获取视频封面，不能嵌入音频。");
        }
        cover = (u->scheme == "http") ? ("https://" + u->host + u->path + u->query) : raw;
    }

    std::string alb = (collectionTitle && !Trim(*collectionTitle).empty()) ? *collectionTitle
                      : (video.collectionTitle && !Trim(*video.collectionTitle).empty()) ? *video.collectionTitle
                      : video.title;

    AudioMetadata meta;
    meta.coverUrl = cover;
    if (artist && video.ownerId && *video.ownerId > 0 && !Trim(video.owner).empty()) meta.artist = video.owner;
    if (title) meta.title = trackTitle;
    if (album && !Trim(alb).empty()) meta.album = alb;
    meta.trackNumber = number;
    return meta;
}

} // namespace bili
