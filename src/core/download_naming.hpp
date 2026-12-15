#pragma once

#include "core/bili_api.hpp"
#include <filesystem>
#include <optional>
#include <string>

namespace bili {

enum class BatchFormat { Automatic, Mp4, Matroska };

class DownloadNaming {
public:
    static std::string SafeComponent(const std::string& text);
    static bool NeedsFolder(const VideoInfo& video);
    static std::filesystem::path Folder(const std::filesystem::path& root, const VideoInfo& video);
    static std::string AudioTitle(const VideoInfo& video, const VideoPage* page, const std::optional<std::string>& collectionItemTitle = std::nullopt);
    static std::string AudioBaseName(const VideoInfo& video, const VideoPage* page, const std::optional<std::string>& collectionItemTitle = std::nullopt);
    static std::string BaseName(const VideoInfo& video, const VideoPage* page, int pageNumber, const VideoStream* stream, const AudioStream* audio);
};

class BatchPolicy {
public:
    static bool NeedsMatroska(const AudioStream& audio);
    static bool ChooseMatroska(BatchFormat format, const AudioStream* audio);
    static bool OutputAlreadyExists(BatchFormat format, const std::filesystem::path& mp4Path, const std::filesystem::path& mkvPath);
    static std::string FileName(const std::string& bvid, int number, const std::string& label, bool audioOnly, bool matroska = false);
    static std::optional<VideoStream> ChooseVideo(const std::vector<VideoStream>& streams, const VideoStream* preferred = nullptr);
    static std::optional<AudioStream> ChooseAudio(const std::vector<AudioStream>& streams, const AudioStream* preferred = nullptr);
};

} // namespace bili
