#pragma once

#include "core/app_settings.hpp"
#include "core/aria2_session.hpp"
#include "core/audio_metadata.hpp"
#include "core/bili_api.hpp"
#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace bili {

enum class VideoProcessing { Copy, Nvenc, Qsv, Amf, Software };

class MediaDownload {
public:
    static int ActiveCount();
    static TransferOptions CurrentOptions();
    static void Configure(const TransferOptions& options);
    static void SetOptionsChangedCallback(std::function<void()> cb);
    static bool IsRetryableTransferError(const std::string& message);

    static void InSlot(
        const std::function<void()>& work,
        const std::atomic<bool>* cancel = nullptr,
        const std::function<bool()>& canStart = nullptr,
        TransferControl* control = nullptr);

    static void Download(
        const std::optional<std::vector<std::string>>& videoUrls,
        const std::optional<std::vector<std::string>>& audioUrls,
        const std::optional<std::string>& coverUrl,
        const std::filesystem::path& destination,
        const std::string& userAgent,
        const std::function<void(const std::string&)>& progress,
        VideoProcessing processing = VideoProcessing::Copy,
        TransferControl* control = nullptr,
        const std::function<bool()>& canStart = nullptr);

    static void DownloadFresh(
        BiliApi& api,
        const std::string& bvid,
        const VideoPage& page,
        const std::optional<VideoStream>& preferredVideo,
        const std::optional<AudioStream>& preferredAudio,
        bool allowPreview,
        int64_t sessionVersion,
        const std::filesystem::path& destination,
        const std::string& userAgent,
        const std::function<void(const std::string&)>& progress,
        VideoProcessing processing = VideoProcessing::Copy,
        TransferControl* control = nullptr,
        const std::optional<AudioMetadata>& audioMetadata = std::nullopt);

    static void DownloadWithinSlot(
        const std::optional<std::vector<std::string>>& videoUrls,
        const std::optional<std::vector<std::string>>& audioUrls,
        const std::optional<std::string>& coverUrl,
        const std::filesystem::path& destination,
        const std::string& userAgent,
        const std::function<void(const std::string&)>& progress,
        VideoProcessing processing = VideoProcessing::Copy,
        TransferControl* control = nullptr,
        const std::optional<AudioMetadata>& audioMetadata = std::nullopt,
        const std::vector<LegacySegment>& legacySegments = {});

    static void ValidateMediaTools(const std::function<void(const std::string&)>& progress = nullptr, const std::atomic<bool>* cancel = nullptr);
    static void ValidateEncoder(VideoProcessing processing, const std::atomic<bool>* cancel = nullptr);
    static bool ValidateCompleteVideo(const std::filesystem::path& path, std::optional<double> expectedDuration, const std::atomic<bool>* cancel = nullptr, bool requireAudio = true);

    static std::string RunProcess(const std::string& executable, const std::vector<std::string>& args, int timeoutMs = 0, const std::atomic<bool>* cancel = nullptr);
    static std::filesystem::path ResolveExecutable(const std::string& executable);

private:
    static void ConcatenateLegacy(const std::vector<std::filesystem::path>& files, const std::filesystem::path& output, const std::atomic<bool>* cancel);
    static void ProcessMedia(
        const std::optional<std::filesystem::path>& video,
        const std::optional<std::filesystem::path>& audio,
        const std::filesystem::path& output,
        VideoProcessing processing,
        const std::atomic<bool>* cancel,
        const std::optional<AudioMetadata>& audioMetadata,
        const std::optional<std::filesystem::path>& coverFile);
};

} // namespace bili
