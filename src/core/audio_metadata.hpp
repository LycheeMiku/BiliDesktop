#pragma once

#include "core/bili_api.hpp"
#include <optional>
#include <string>

namespace bili {

struct AudioMetadata {
    std::optional<std::string> coverUrl;
    std::optional<std::string> artist;
    std::optional<std::string> title;
    std::optional<std::string> album;
    std::optional<int> trackNumber;
};

struct AudioMetadataOptions {
    bool embedCover = false;
    bool artist = false;
    bool title = false;
    bool album = false;

    bool Enabled() const { return embedCover || artist || title || album; }

    std::optional<AudioMetadata> ForVideo(
        const VideoInfo& video,
        const VideoPage* page,
        std::optional<int> collectionNumber = std::nullopt,
        const std::optional<std::string>& collectionTitle = std::nullopt,
        const std::optional<std::string>& collectionItemTitle = std::nullopt) const;
};

} // namespace bili
