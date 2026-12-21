#include "core/media_download.hpp"
#include "core/http_client.hpp"
#include "core/media_tools.hpp"
#include "core/ranged_download.hpp"
#include "core/utf8.hpp"

#include <windows.h>
#include <json.hpp>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace bili {

namespace {

std::mutex g_slotMutex;
std::condition_variable g_slotCv;
int g_activeCount = 0;
TransferOptions g_options{8, 16, 4};
std::function<void()> g_optionsChangedCb;

std::mutex g_toolsMutex;
bool g_toolsValidated = false;
std::filesystem::path g_validatedFfmpeg;
std::filesystem::path g_validatedFfprobe;

std::string EncoderName(VideoProcessing processing) {
    switch (processing) {
        case VideoProcessing::Nvenc: return "h264_nvenc";
        case VideoProcessing::Qsv: return "h264_qsv";
        case VideoProcessing::Amf: return "h264_amf";
        case VideoProcessing::Software: return "libx264";
        default: throw std::invalid_argument("不支持的编码器。");
    }
}

std::wstring QuoteArg(const std::string& argUtf8) {
    std::wstring arg = ToWide(argUtf8);
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    for (auto it = arg.begin(); ; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') { ++it; ++backslashes; }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        } else if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

void AcquireSlot(const std::atomic<bool>* cancel) {
    std::unique_lock lock(g_slotMutex);
    for (;;) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        if (g_options.maxConcurrentTasks == 0 || g_activeCount < g_options.maxConcurrentTasks) {
            ++g_activeCount;
            return;
        }
        g_slotCv.wait_for(lock, std::chrono::milliseconds(100));
    }
}

void ReleaseSlot() {
    {
        std::lock_guard lock(g_slotMutex);
        if (g_activeCount > 0) --g_activeCount;
    }
    g_slotCv.notify_all();
}

void ValidateHttpsUrl(const std::string& url) {
    auto u = HttpClient::ParseUrl(url);
    if (!u || u->scheme != "https") throw std::runtime_error("媒体地址无效。");
}

} // namespace

int MediaDownload::ActiveCount() {
    std::lock_guard lock(g_slotMutex);
    return g_activeCount;
}

TransferOptions MediaDownload::CurrentOptions() {
    std::lock_guard lock(g_slotMutex);
    return g_options;
}

void MediaDownload::Configure(const TransferOptions& options) {
    if (options.connections < 1 || options.connections > 64 || options.cacheMiB < 0 || options.cacheMiB > 512 || options.maxConcurrentTasks < 0) {
        throw std::invalid_argument("连接数、缓存大小或最大并发任务数超出范围。");
    }
    std::function<void()> cb;
    {
        std::lock_guard lock(g_slotMutex);
        g_options = options;
        cb = g_optionsChangedCb;
    }
    g_slotCv.notify_all();
    if (cb) cb();
}

void MediaDownload::SetOptionsChangedCallback(std::function<void()> cb) {
    std::lock_guard lock(g_slotMutex);
    g_optionsChangedCb = std::move(cb);
}

bool MediaDownload::IsRetryableTransferError(const std::string& message) {
    auto low = ToLowerAscii(message);
    if (low.find("已取消") != std::string::npos ||
        low.find("已存在") != std::string::npos ||
        low.find("不支持") != std::string::npos ||
        low.find("预览") != std::string::npos ||
        low.find("无权") != std::string::npos ||
        low.find("drm") != std::string::npos ||
        low.find("会话已变化") != std::string::npos ||
        low.find("规则或登录会话已变化") != std::string::npos ||
        low.find("没有可用") != std::string::npos ||
        low.find("未找到 ffmpeg") != std::string::npos ||
        low.find("未找到 ffprobe") != std::string::npos ||
        low.find("未找到 aria2c") != std::string::npos) {
        return false;
    }
    return true;
}

void MediaDownload::InSlot(
    const std::function<void()>& work,
    const std::atomic<bool>* cancel,
    const std::function<bool()>& canStart,
    TransferControl* control) {
    const std::atomic<bool>* effectiveCancel = control ? &control->CancelFlag() : cancel;
    for (;;) {
        if (control) control->WaitResumeOrCancel();
        AcquireSlot(effectiveCancel);
        if (!control || !control->IsPaused()) break;
        ReleaseSlot();
    }
    bool slotHeld = true;
    if (control) {
        control->SetPausedWait([&] {
            if (slotHeld) { ReleaseSlot(); slotHeld = false; }
            for (;;) {
                control->WaitResumeOrCancel();
                AcquireSlot(effectiveCancel);
                slotHeld = true;
                if (canStart && !canStart()) throw std::runtime_error("下载规则或登录会话已变化，未启动任务。");
                if (!control->IsPaused()) return;
                ReleaseSlot();
                slotHeld = false;
            }
        });
    }
    struct SlotGuard {
        TransferControl* ctrl;
        bool& held;
        ~SlotGuard() {
            if (ctrl) ctrl->SetPausedWait(nullptr);
            if (held) ReleaseSlot();
        }
    } guard{control, slotHeld};

    if (effectiveCancel && effectiveCancel->load()) throw std::runtime_error("已取消");
    if (canStart && !canStart()) throw std::runtime_error("下载规则或登录会话已变化，未启动任务。");
    work();
}

void MediaDownload::Download(
    const std::optional<std::vector<std::string>>& videoUrls,
    const std::optional<std::vector<std::string>>& audioUrls,
    const std::optional<std::string>& coverUrl,
    const std::filesystem::path& destination,
    const std::string& userAgent,
    const std::function<void(const std::string&)>& progress,
    VideoProcessing processing,
    TransferControl* control,
    const std::function<bool()>& canStart) {
    if (progress) progress("等待下载任务…");
    InSlot([&] {
        DownloadWithinSlot(videoUrls, audioUrls, coverUrl, destination, userAgent, progress, processing, control);
    }, control ? &control->CancelFlag() : nullptr, canStart, control);
}

void MediaDownload::DownloadFresh(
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
    VideoProcessing processing,
    TransferControl* control,
    const std::optional<AudioMetadata>& audioMetadata) {
    if (!preferredVideo && !preferredAudio) throw std::invalid_argument("请选择下载内容。");
    if (progress) progress("等待下载任务…");
    const std::atomic<bool>* cancel = control ? &control->CancelFlag() : nullptr;

    InSlot([&] {
        if (control) control->WaitIfPaused();
        if (std::filesystem::exists(destination)) throw std::runtime_error("目标文件已存在，请选择其他文件名。");
        if (progress) progress("正在刷新下载地址…");
        auto streams = api.GetStreamsForPage(bvid, page, cancel);
        if (control) control->WaitIfPaused();
        if (api.SessionVersion() != sessionVersion) throw std::runtime_error("登录会话已变化，请重新解析视频。");
        if (streams.isPreview && !allowPreview) throw std::runtime_error("当前账号只能获取预览，请重新解析视频。");

        std::optional<VideoStream> selV;
        if (preferredVideo) {
            for (const auto& v : streams.video) {
                if (v.quality == preferredVideo->quality && v.codec == preferredVideo->codec && v.bandwidth == preferredVideo->bandwidth) { selV = v; break; }
            }
            if (!selV) {
                for (const auto& v : streams.video) {
                    if (v.quality == preferredVideo->quality && v.codec == preferredVideo->codec) { selV = v; break; }
                }
            }
            if (!selV) throw std::runtime_error("所选音视频流已不可用，请重新解析视频。");
        }
        std::optional<AudioStream> selA;
        if (preferredAudio) {
            for (const auto& a : streams.audio) {
                if (a.quality == preferredAudio->quality && a.codec == preferredAudio->codec && a.bandwidth == preferredAudio->bandwidth) { selA = a; break; }
            }
            if (!selA) {
                for (const auto& a : streams.audio) {
                    if (a.quality == preferredAudio->quality && a.codec == preferredAudio->codec) { selA = a; break; }
                }
            }
            if (!selA) throw std::runtime_error("所选音视频流已不可用，请重新解析视频。");
        }

        std::optional<std::vector<std::string>> vUrls = selV ? std::optional(selV->AllUrls()) : std::nullopt;
        std::optional<std::vector<std::string>> aUrls = selA ? std::optional(selA->AllUrls()) : std::nullopt;
        std::vector<LegacySegment> legacy;
        if (selV && !selV->legacySegments.empty()) legacy = selV->legacySegments;
        else if (selA && !selA->legacySegments.empty()) legacy = selA->legacySegments;

        DownloadWithinSlot(vUrls, aUrls, std::nullopt, destination, userAgent, progress, processing, control, audioMetadata, legacy);
    }, cancel, [&] { return api.SessionVersion() == sessionVersion; }, control);
}

void MediaDownload::DownloadWithinSlot(
    const std::optional<std::vector<std::string>>& videoUrls,
    const std::optional<std::vector<std::string>>& audioUrls,
    const std::optional<std::string>& coverUrl,
    const std::filesystem::path& destination,
    const std::string& userAgent,
    const std::function<void(const std::string&)>& progress,
    VideoProcessing processing,
    TransferControl* control,
    const std::optional<AudioMetadata>& audioMetadata,
    const std::vector<LegacySegment>& legacySegments) {
    if ((coverUrl && (videoUrls || audioUrls)) || (!coverUrl && !videoUrls && !audioUrls)) {
        throw std::invalid_argument("请选择下载内容。");
    }
    if (audioMetadata && (videoUrls || !audioUrls || coverUrl)) {
        throw std::invalid_argument("音频元数据仅适用于仅音频下载。");
    }
    if ((videoUrls && videoUrls->empty()) || (audioUrls && audioUrls->empty())) {
        throw std::invalid_argument("媒体地址列表为空。");
    }
    if (videoUrls) for (const auto& u : *videoUrls) ValidateHttpsUrl(u);
    if (audioUrls) for (const auto& u : *audioUrls) ValidateHttpsUrl(u);
    for (const auto& s : legacySegments) for (const auto& u : s.AllUrls()) ValidateHttpsUrl(u);
    if (coverUrl) ValidateHttpsUrl(*coverUrl);
    if (audioMetadata && audioMetadata->coverUrl) ValidateHttpsUrl(*audioMetadata->coverUrl);

    std::string ext = ToLowerAscii(ToUtf8(destination.extension().wstring()));
    if (!coverUrl && ((ext != ".mp4" && ext != ".m4a" && ext != ".mkv") || (ext == ".m4a" && videoUrls))) {
        throw std::invalid_argument("不支持的输出格式。");
    }
    if (std::filesystem::exists(destination)) throw std::runtime_error("目标文件已存在，请选择其他文件名。");

    const std::atomic<bool>* cancel = control ? &control->CancelFlag() : nullptr;
    auto parent = std::filesystem::absolute(destination).parent_path();
    std::filesystem::create_directories(parent);
    auto work = parent / (L".bili-" + ToWide(NewUuidHex()));
    std::filesystem::create_directories(work);

    bool completed = false;
    bool canceled = false;
    try {
        if (control) {
            control->PrepareTransfer();
            control->WaitIfPaused();
        }
        if (!coverUrl) {
            if (progress) progress("正在检查媒体工具…");
            ValidateMediaTools(progress, cancel);
        }
        if (videoUrls && processing != VideoProcessing::Copy) {
            if (progress) progress("正在检测所选编码器…");
            ValidateEncoder(processing, cancel);
        }

        auto options = CurrentOptions();
        std::unique_ptr<AriaSession> aria;

        auto downloadFile = [&](const std::vector<std::string>& urls, const std::string& fileName, const std::string& stageLabel, bool allowRanged = true) {
            auto targetPath = work / PathFromUtf8(fileName);
            if (allowRanged) {
                auto result = RangedDownloader::Download(urls, targetPath, progress, stageLabel, userAgent, options.connections, control);
                if (result == RangedDownloadResult::Completed) return;
                std::error_code ec;
                std::filesystem::remove(targetPath, ec);
            }
            if (!aria) aria = AriaSession::Start(options.cacheMiB, cancel);
            try {
                aria->Download(urls, work, fileName, progress, stageLabel, userAgent, options.connections, control);
            } catch (const std::exception& ex) {
                if (cancel && cancel->load()) throw;
                if (!aria->Ipv6Disabled() && AriaSession::IsIpv6UnreachableError(ex.what())) {
                    AriaSession::ForceIpv4ForSession();
                    aria = AriaSession::Start(options.cacheMiB, cancel, true);
                    std::error_code ec;
                    std::filesystem::remove(targetPath, ec);
                    std::filesystem::remove(work / PathFromUtf8(fileName + ".aria2"), ec);
                    aria->Download(urls, work, fileName, progress, stageLabel, userAgent, options.connections, control);
                } else {
                    throw;
                }
            }
        };

        if (coverUrl) {
            downloadFile({*coverUrl}, "cover", "封面", false);
            if (control) control->WaitIfPaused();
            auto coverPath = work / L"cover";
            if (std::filesystem::file_size(coverPath) == 0) throw std::runtime_error("封面文件为空。");
            std::filesystem::rename(coverPath, destination);
            completed = true;
            std::error_code ec;
            std::filesystem::remove_all(work, ec);
            return;
        }

        std::optional<std::filesystem::path> legacyInput;
        std::vector<std::filesystem::path> legacyPieces;
        if (!legacySegments.empty()) {
            for (size_t i = 0; i < legacySegments.size(); ++i) {
                char nm[64]{};
                std::snprintf(nm, sizeof(nm), "legacy-%05zu.media", i);
                downloadFile(legacySegments[i].AllUrls(), nm, "视频", true);
                legacyPieces.push_back(work / PathFromUtf8(nm));
            }
            legacyInput = work / L"legacy.mkv";
        } else {
            if (videoUrls) downloadFile(*videoUrls, "video.m4s", "视频", true);
            if (audioUrls) downloadFile(*audioUrls, "audio.m4s", "音频", true);
        }

        std::optional<std::filesystem::path> coverFile;
        if (audioMetadata && audioMetadata->coverUrl) {
            downloadFile({*audioMetadata->coverUrl}, "metadata-cover", "封面", false);
            auto cp = work / L"metadata-cover";
            if (std::filesystem::file_size(cp) == 0) throw std::runtime_error("封面文件为空。");
            coverFile = cp;
        }

        if (control) control->BeginProcessing();
        if (progress) progress("正在处理媒体文件…");
        if (!legacyPieces.empty()) ConcatenateLegacy(legacyPieces, *legacyInput, cancel);

        auto output = work / PathFromUtf8("output" + ext);
        std::optional<std::filesystem::path> vPath = videoUrls ? std::optional(legacyInput.value_or(work / L"video.m4s")) : std::nullopt;
        std::optional<std::filesystem::path> aPath = audioUrls ? std::optional(legacyInput.value_or(work / L"audio.m4s")) : std::nullopt;
        ProcessMedia(vPath, aPath, output, processing, cancel, audioMetadata, coverFile);

        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        std::filesystem::rename(output, destination);
        completed = true;
    } catch (const std::exception&) {
        if (cancel && cancel->load()) canceled = true;
        std::error_code ec;
        std::filesystem::remove_all(work, ec);
        throw;
    }
    if (completed) {
        std::error_code ec;
        std::filesystem::remove_all(work, ec);
    }
}

void MediaDownload::ConcatenateLegacy(const std::vector<std::filesystem::path>& files, const std::filesystem::path& output, const std::atomic<bool>* cancel) {
    auto listPath = output;
    listPath += L".ffconcat";
    std::string contents = "ffconcat version 1.0\n";
    for (const auto& f : files) {
        std::string p = ReplaceAll(PathToUtf8(std::filesystem::absolute(f)), "\\", "/");
        p = ReplaceAll(std::move(p), "'", "'\\''");
        contents += "file '" + p + "'\n";
    }
    WriteAllTextAtomic(listPath, contents);
    try {
        RunProcess("ffmpeg", {"-nostdin", "-v", "error", "-f", "concat", "-safe", "0", "-i", PathToUtf8(listPath), "-map", "0:v:0?", "-map", "0:a:0?", "-c", "copy", "-n", PathToUtf8(output)}, 0, cancel);
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(listPath, ec);
        throw;
    }
    std::error_code ec;
    std::filesystem::remove(listPath, ec);
}

void MediaDownload::ValidateMediaTools(const std::function<void(const std::string&)>& progress, const std::atomic<bool>* cancel) {
    {
        std::lock_guard lock(g_toolsMutex);
        if (g_toolsValidated) {
            std::error_code ec1, ec2;
            if (!g_validatedFfmpeg.empty() && !g_validatedFfprobe.empty() &&
                std::filesystem::exists(g_validatedFfmpeg, ec1) &&
                std::filesystem::exists(g_validatedFfprobe, ec2)) {
                return;
            }
            g_toolsValidated = false;
        }
    }
    std::lock_guard lock(g_toolsMutex);
    if (g_toolsValidated) {
        std::error_code ec1, ec2;
        if (!g_validatedFfmpeg.empty() && !g_validatedFfprobe.empty() &&
            std::filesystem::exists(g_validatedFfmpeg, ec1) &&
            std::filesystem::exists(g_validatedFfprobe, ec2)) {
            return;
        }
        g_toolsValidated = false;
    }
    auto check = [&] {
        RunProcess("ffmpeg", {"-version"}, 10000, cancel);
        RunProcess("ffprobe", {"-version"}, 10000, cancel);
    };
    try {
        check();
    } catch (...) {
        if (cancel && cancel->load()) throw;
        auto ff = ResolveExecutable("ffmpeg");
        auto fp = ResolveExecutable("ffprobe");
        if (!std::filesystem::exists(ff) || !std::filesystem::exists(fp)) {
            MediaTools::Ensure(progress, cancel);
            check();
        } else {
            throw;
        }
    }
    auto ff = ResolveExecutable("ffmpeg");
    auto fp = ResolveExecutable("ffprobe");
    std::error_code ec1, ec2;
    if (std::filesystem::exists(ff, ec1) && std::filesystem::exists(fp, ec2)) {
        g_validatedFfmpeg = ff;
        g_validatedFfprobe = fp;
        g_toolsValidated = true;
    }
}

void MediaDownload::ValidateEncoder(VideoProcessing processing, const std::atomic<bool>* cancel) {
    if (processing == VideoProcessing::Copy) return;
    std::string enc = EncoderName(processing);
    try {
        RunProcess("ffmpeg", {"-nostdin", "-v", "error", "-f", "lavfi", "-i", "color=size=192x108:rate=1", "-frames:v", "1", "-c:v", enc, "-f", "null", "-"}, 15000, cancel);
    } catch (const std::exception& ex) {
        throw std::runtime_error("编码器 " + enc + " 不可用：" + ex.what());
    }
}

bool MediaDownload::ValidateCompleteVideo(const std::filesystem::path& path, std::optional<double> expectedDuration, const std::atomic<bool>* cancel, bool requireAudio) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || std::filesystem::file_size(path, ec) == 0) return false;
    ValidateMediaTools(nullptr, cancel);
    try {
        std::string probe = RunProcess("ffprobe", {"-v", "error", "-show_entries", "stream=codec_type:stream_disposition=attached_pic:format=duration", "-of", "json", PathToUtf8(path)}, 30000, cancel);
        auto j = nlohmann::json::parse(probe);
        if (!j.contains("streams") || !j["streams"].is_array()) return false;
        bool hasVideo = false, hasAudio = false;
        for (const auto& s : j["streams"]) {
            std::string type = s.value("codec_type", "");
            if (type == "video") {
                int attached = 0;
                if (s.contains("disposition") && s["disposition"].is_object()) attached = s["disposition"].value("attached_pic", 0);
                if (attached == 0) hasVideo = true;
            } else if (type == "audio") {
                hasAudio = true;
            }
        }
        if (!hasVideo || (requireAudio && !hasAudio) || (!requireAudio && hasAudio)) return false;
        if (!j.contains("format") || !j["format"].contains("duration")) return false;
        double seconds = std::stod(j["format"]["duration"].get<std::string>());
        if (!std::isfinite(seconds) || seconds <= 0) return false;
        if (expectedDuration && *expectedDuration > 0) {
            double tol = std::max(2.0, std::min(30.0, (*expectedDuration) * 0.02));
            if (seconds + tol < *expectedDuration) return false;
        }
        RunProcess("ffmpeg", {"-nostdin", "-v", "error", "-xerror", "-err_detect", "explode", "-i", PathToUtf8(path), "-map", "0:V:0", "-map", requireAudio ? "0:a:0" : "0:a:0?", "-f", "null", "-"}, 0, cancel);
        return true;
    } catch (...) {
        if (cancel && cancel->load()) throw;
        return false;
    }
}

void MediaDownload::ProcessMedia(
    const std::optional<std::filesystem::path>& video,
    const std::optional<std::filesystem::path>& audio,
    const std::filesystem::path& output,
    VideoProcessing processing,
    const std::atomic<bool>* cancel,
    const std::optional<AudioMetadata>& audioMetadata,
    const std::optional<std::filesystem::path>& coverFile) {
    if (!video && !audio) throw std::invalid_argument("没有媒体输入。");
    bool matroska = EqualsIgnoreCaseAscii(ToUtf8(output.extension().wstring()), ".mkv");
    std::optional<std::filesystem::path> normalizedCover;
    try {
        if (coverFile) {
            normalizedCover = std::filesystem::absolute(output).parent_path() / (L".cover-" + ToWide(NewUuidHex()) + L".jpg");
            RunProcess("ffmpeg", {"-nostdin", "-v", "error", "-i", PathToUtf8(*coverFile), "-frames:v", "1", "-c:v", "mjpeg", "-q:v", "3", "-n", PathToUtf8(*normalizedCover)}, 0, cancel);
        }
        std::vector<std::string> args = {"-nostdin", "-v", "error"};
        if (video) { args.push_back("-i"); args.push_back(PathToUtf8(*video)); }
        if (audio) { args.push_back("-i"); args.push_back(PathToUtf8(*audio)); }
        if (normalizedCover && !matroska) { args.push_back("-i"); args.push_back(PathToUtf8(*normalizedCover)); }
        if (video) { args.push_back("-map"); args.push_back("0:v:0"); }
        if (audio) { args.push_back("-map"); args.push_back(video ? "1:a:0" : "0:a:0"); }
        if (video) {
            args.push_back("-c:v");
            args.push_back(processing == VideoProcessing::Copy ? "copy" : EncoderName(processing));
            if (processing == VideoProcessing::Software) { args.push_back("-crf"); args.push_back("20"); }
        }
        if (audio) { args.push_back("-c:a"); args.push_back("copy"); }
        if (normalizedCover) {
            if (matroska) {
                args.insert(args.end(), {"-attach", PathToUtf8(*normalizedCover), "-metadata:s:t", "mimetype=image/jpeg", "-metadata:s:t", "filename=cover.jpg"});
            } else {
                args.insert(args.end(), {"-map", "1:v:0", "-c:v:0", "copy", "-disposition:v:0", "attached_pic"});
            }
        }
        if (audioMetadata) {
            if (audioMetadata->artist) { args.push_back("-metadata"); args.push_back("artist=" + *audioMetadata->artist); }
            if (audioMetadata->title) { args.push_back("-metadata"); args.push_back("title=" + *audioMetadata->title); }
            if (audioMetadata->album) { args.push_back("-metadata"); args.push_back("album=" + *audioMetadata->album); }
            if (audioMetadata->trackNumber && *audioMetadata->trackNumber > 0) {
                args.push_back("-metadata");
                args.push_back("track=" + std::to_string(*audioMetadata->trackNumber));
            }
        }
        args.push_back("-n");
        args.push_back(PathToUtf8(output));
        RunProcess("ffmpeg", args, 0, cancel);

        std::string probe = RunProcess("ffprobe", {"-v", "error", "-show_entries", "stream=codec_type", "-of", "csv=p=0", PathToUtf8(output)}, 30000, cancel);
        bool hasVideo = false, hasAudio = false, hasAttach = false;
        for (auto line : Split(probe, '\n', true)) {
            line = Trim(line);
            if (line == "video") hasVideo = true;
            else if (line == "audio") hasAudio = true;
            else if (line == "attachment") hasAttach = true;
        }
        if ((video && !hasVideo) || (audio && !hasAudio)) throw std::runtime_error("输出文件缺少所选的音频或视频流。");
        if (normalizedCover && !hasVideo && !hasAttach) throw std::runtime_error("输出文件缺少所选封面。");
    } catch (...) {
        if (normalizedCover) { std::error_code ec; std::filesystem::remove(*normalizedCover, ec); }
        throw;
    }
    if (normalizedCover) { std::error_code ec; std::filesystem::remove(*normalizedCover, ec); }
}

std::filesystem::path MediaDownload::ResolveExecutable(const std::string& executable) {
    if (executable != "ffmpeg" && executable != "ffprobe") return PathFromUtf8(executable);
    auto bundled = ExecutableDir() / L"vendor" / L"ffmpeg" / PathFromUtf8(executable + ".exe");
    if (std::filesystem::exists(bundled)) return bundled;
    auto installed = MediaTools::InstallDirectory();
    if (MediaTools::Installed(installed)) return installed / PathFromUtf8(executable + ".exe");
    return PathFromUtf8(executable + ".exe");
}

std::string MediaDownload::RunProcess(const std::string& executable, const std::vector<std::string>& args, int timeoutMs, const std::atomic<bool>* cancel) {
    auto resolved = ResolveExecutable(executable);
    std::wstring cmd = QuoteArg(PathToUtf8(resolved));
    for (const auto& a : args) {
        cmd.push_back(L' ');
        cmd += QuoteArg(a);
    }

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE outRead = nullptr, outWrite = nullptr, errRead = nullptr, errWrite = nullptr;
    CreatePipe(&outRead, &outWrite, &sa, 0);
    CreatePipe(&errRead, &errWrite, &sa, 0);
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = outWrite;
    si.hStdError = errWrite;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(outWrite);
    CloseHandle(errWrite);
    if (!ok) {
        CloseHandle(outRead);
        CloseHandle(errRead);
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND && (executable == "ffmpeg" || executable == "ffprobe")) {
            throw std::runtime_error("未找到 " + executable + "。请将 ffmpeg.exe 和 ffprobe.exe 放入程序目录的 vendor/ffmpeg 文件夹，或安装到系统 PATH。");
        }
        throw std::runtime_error("无法启动 " + executable);
    }
    CloseHandle(pi.hThread);

    std::string stdoutStr, stderrStr;
    auto readPipe = [](HANDLE h, std::string& dst) {
        char buf[4096];
        DWORD n = 0;
        while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) dst.append(buf, n);
    };
    std::thread tOut(readPipe, outRead, std::ref(stdoutStr));
    std::thread tErr(readPipe, errRead, std::ref(stderrStr));

    auto start = std::chrono::steady_clock::now();
    bool timedOut = false, wasCanceled = false;
    for (;;) {
        DWORD w = WaitForSingleObject(pi.hProcess, 50);
        if (w == WAIT_OBJECT_0) break;
        if (cancel && cancel->load()) {
            wasCanceled = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 3000);
            break;
        }
        if (timeoutMs > 0 && std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count() > timeoutMs) {
            timedOut = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 3000);
            break;
        }
    }

    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    tOut.join();
    tErr.join();
    CloseHandle(outRead);
    CloseHandle(errRead);

    if (wasCanceled) throw std::runtime_error("已取消");
    if (timedOut) throw std::runtime_error(executable + " 执行超时。");
    if (exitCode != 0) throw std::runtime_error(executable + " 失败：" + Trim(stderrStr));
    return stdoutStr;
}

} // namespace bili
