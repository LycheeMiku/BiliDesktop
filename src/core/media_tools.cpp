#include "core/media_tools.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <miniz.h>
#include <fstream>
#include <mutex>
#include <stdexcept>

namespace bili {

namespace {
constexpr const char* kPackageUrl = "https://www.gyan.dev/ffmpeg/builds/packages/ffmpeg-9.0.2-essentials_build.zip";
constexpr const char* kPackageHash = "60f467265b1e312373dbcd92200c2618a74850f98d3d078e94296bb3fa2047ba";
constexpr int64_t kMaxPackageBytes = 200LL * 1024 * 1024;
std::mutex g_installMutex;
} // namespace

std::filesystem::path MediaTools::InstallDirectory() {
    return LocalAppDataDir() / L"BiliDesktop" / L"tools" / L"ffmpeg-9.0.2-essentials";
}

bool MediaTools::Installed(const std::filesystem::path& dir) {
    std::error_code ec;
    return std::filesystem::exists(dir / L"ffmpeg.exe", ec) &&
           std::filesystem::exists(dir / L"ffprobe.exe", ec) &&
           std::filesystem::exists(dir / L"LICENSE", ec);
}

void MediaTools::Ensure(const std::function<void(const std::string&)>& progress, const std::atomic<bool>* cancel) {
    if (progress) progress("等待准备 FFmpeg…");
    std::lock_guard lock(g_installMutex);
    auto target = InstallDirectory();
    if (Installed(target)) return;
    if (cancel && cancel->load()) throw std::runtime_error("已取消");

    auto parent = target.parent_path();
    std::filesystem::create_directories(parent);
    auto archive = parent / (L".ffmpeg-download-" + ToWide(NewUuidHex()) + L".zip");

    try {
        if (progress) progress("正在下载 FFmpeg（约 110 MB）…");
        HttpRequest req;
        req.url = kPackageUrl;
        req.followRedirects = false;
        req.autoDecompress = false;
        req.connectTimeoutMs = 30000;
        req.receiveTimeoutMs = 45000;

        std::ofstream out(archive, std::ios::binary | std::ios::trunc);
        if (!out) throw std::runtime_error("无法创建 FFmpeg 临时下载文件。");

        int64_t total = 0;
        int64_t lastReported = 0;
        int status = HttpClient::StreamGet(req, [&](const uint8_t* data, size_t len, std::optional<int64_t> expectedLen) -> bool {
            if (cancel && cancel->load()) return false;
            if (expectedLen && (*expectedLen <= 0 || *expectedLen > kMaxPackageBytes)) {
                throw std::runtime_error("FFmpeg 下载包大小无效。");
            }
            total += static_cast<int64_t>(len);
            if (total > kMaxPackageBytes) throw std::runtime_error("FFmpeg 下载包大小超出限制。");
            out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
            if (progress && total - lastReported >= 1024 * 1024) {
                lastReported = total;
                std::string exp = expectedLen ? std::to_string(*expectedLen / (1024 * 1024)) : "?";
                progress("正在下载 FFmpeg：" + std::to_string(total / (1024 * 1024)) + " / " + exp + " MiB");
            }
            return true;
        }, cancel);
        out.close();

        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        if (status < 200 || status >= 300) throw std::runtime_error("下载 FFmpeg 失败 (HTTP " + std::to_string(status) + ")");

        if (progress) progress("正在校验并准备 FFmpeg…");
        InstallArchive(archive, kPackageHash, target, cancel);
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(archive, ec);
        throw;
    }
    std::error_code ec;
    std::filesystem::remove(archive, ec);
}

void MediaTools::InstallArchive(const std::filesystem::path& archive, const std::string& expectedHash, const std::filesystem::path& target, const std::atomic<bool>* cancel) {
    if (cancel && cancel->load()) throw std::runtime_error("已取消");
    std::string actual = Sha256FileHexLower(archive);
    if (!EqualsIgnoreCaseAscii(actual, expectedHash)) {
        throw std::runtime_error("FFmpeg 下载包校验失败。");
    }

    auto parent = target.parent_path();
    std::filesystem::create_directories(parent);
    auto staging = parent / (L".ffmpeg-stage-" + ToWide(NewUuidHex()));
    std::filesystem::create_directories(staging);

    try {
        mz_zip_archive zip{};
        if (!mz_zip_reader_init_file(&zip, PathToUtf8(archive).c_str(), 0)) {
            throw std::runtime_error("FFmpeg 下载包内容无效。");
        }
        struct ZipGuard {
            mz_zip_archive* z;
            ~ZipGuard() { mz_zip_reader_end(z); }
        } guard{&zip};

        struct Spec { const char* suffix; const char* outName; int slashCount; };
        const Spec specs[] = {
            {"/bin/ffmpeg.exe", "ffmpeg.exe", 2},
            {"/bin/ffprobe.exe", "ffprobe.exe", 2},
            {"/LICENSE", "LICENSE", 1},
        };

        mz_uint numFiles = mz_zip_reader_get_num_files(&zip);
        for (const auto& spec : specs) {
            if (cancel && cancel->load()) throw std::runtime_error("已取消");
            int foundIdx = -1;
            int foundCount = 0;
            mz_zip_archive_file_stat st{};
            for (mz_uint i = 0; i < numFiles; ++i) {
                mz_zip_archive_file_stat cur{};
                if (!mz_zip_reader_file_stat(&zip, i, &cur)) continue;
                std::string name(cur.m_filename);
                int slashes = static_cast<int>(std::count(name.begin(), name.end(), '/'));
                if (slashes == spec.slashCount && EndsWith(name, spec.suffix)) {
                    foundIdx = static_cast<int>(i);
                    st = cur;
                    ++foundCount;
                }
            }
            if (foundCount != 1 || st.m_uncomp_size == 0 || st.m_uncomp_size > static_cast<mz_uint64>(kMaxPackageBytes)) {
                throw std::runtime_error("FFmpeg 下载包内容无效。");
            }
            auto dst = staging / PathFromUtf8(spec.outName);
            if (!mz_zip_reader_extract_to_file(&zip, static_cast<mz_uint>(foundIdx), PathToUtf8(dst).c_str(), 0)) {
                throw std::runtime_error("FFmpeg 下载包内容不完整。");
            }
        }
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        std::error_code ec;
        std::filesystem::rename(staging, target, ec);
        if (ec && !Installed(target)) {
            throw std::runtime_error("FFmpeg 安装目录不完整，请检查后重试。");
        }
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove_all(staging, ec);
        throw;
    }
    std::error_code ec;
    if (std::filesystem::exists(staging, ec)) std::filesystem::remove_all(staging, ec);
}

} // namespace bili
