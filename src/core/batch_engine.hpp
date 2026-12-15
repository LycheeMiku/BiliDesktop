#pragma once

#include "core/audio_metadata.hpp"
#include "core/bili_api.hpp"
#include "core/download_naming.hpp"
#include "core/download_queue.hpp"
#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace bili {

struct BatchJobItem {
    std::string bvid;
    std::string label;
    std::optional<VideoInfo> video;
    std::optional<VideoPage> page;
    int pageNumber = 0;
    std::optional<std::string> collectionTitle;
    std::optional<int> collectionNumber;
    bool selected = true;
    std::string status = "待下载";
};

struct FavoriteTarget {
    int64_t accountId = 0;
    int64_t folderId = 0;
};

class BatchEngine {
public:
    static std::string ResolveOutputPath(
        const std::filesystem::path& directory,
        const VideoInfo& video,
        const VideoPage& page,
        int pageNumber,
        bool audioOnly,
        BatchFormat format,
        const AudioStream* selectedAudio,
        const std::optional<std::string>& collectionItemTitle,
        bool& alreadyExists);

    static void RunBatch(
        BiliApi& api,
        DownloadQueue& queue,
        std::vector<BatchJobItem>& jobs,
        const std::filesystem::path& directory,
        int modeIndex, // 0=AV, 1=VideoOnly, 2=AudioOnly
        BatchFormat format,
        const AudioMetadataOptions& audioOpts,
        const std::optional<FavoriteTarget>& favoriteTarget,
        const std::function<void(size_t index, const std::string& status)>& onItemStatus,
        const std::function<void(const std::string& summary)>& onSummary,
        const std::atomic<bool>* stopFlag,
        class BackupStore* backupStore = nullptr);
};

} // namespace bili
