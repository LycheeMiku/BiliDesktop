#include "core/ranged_download.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace bili {

namespace {

constexpr int64_t kChunkSize = 2LL * 1024 * 1024; // 2 MiB closed-range chunks
constexpr int kMaxChunkAttempts = 5;
constexpr int64_t kStallTimeoutMs = 120000;

struct FileHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    FileHandle() = default;
    explicit FileHandle(HANDLE v) : h(v) {}
    ~FileHandle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    bool Valid() const { return h != INVALID_HANDLE_VALUE; }
};

struct ContentRangeInfo {
    int64_t start = -1;
    int64_t end = -1;
    int64_t total = -1;
};

bool ParseContentRange(const std::string& header, ContentRangeInfo& out) {
    // Expected: "bytes 0-1023/1048576"
    std::string low = ToLowerAscii(Trim(header));
    if (!StartsWith(low, "bytes ")) return false;
    long long s = -1, e = -1, t = -1;
    if (std::sscanf(low.c_str() + 6, "%lld-%lld/%lld", &s, &e, &t) != 3) return false;
    if (s < 0 || e < s || t <= 0 || e >= t) return false;
    out = {static_cast<int64_t>(s), static_cast<int64_t>(e), static_cast<int64_t>(t)};
    return true;
}

bool WriteAllAtOffset(HANDLE hFile, int64_t offset, const uint8_t* data, size_t len, bool& needSeek) {
    if (needSeek) {
        LARGE_INTEGER li{};
        li.QuadPart = offset;
        if (!SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN)) return false;
        needSeek = false;
    }
    size_t pos = 0;
    while (pos < len) {
        DWORD toWrite = static_cast<DWORD>(std::min<size_t>(len - pos, 64 * 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(hFile, data + pos, toWrite, &written, nullptr) || written == 0) {
            return false;
        }
        pos += written;
    }
    return true;
}

void PreallocateFile(const std::filesystem::path& path, int64_t size) {
    auto parent = path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);
    FileHandle fh(CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr));
    if (!fh.Valid()) {
        throw std::runtime_error("无法创建临时下载文件 (Win32 " + std::to_string(GetLastError()) + ")");
    }
    LARGE_INTEGER li{};
    li.QuadPart = size;
    if (!SetFilePointerEx(fh.h, li, nullptr, FILE_BEGIN) || !SetEndOfFile(fh.h)) {
        throw std::runtime_error("无法预分配下载文件空间 (Win32 " + std::to_string(GetLastError()) + ")");
    }
}

void EmitProgress(
    TransferControl* control,
    const std::function<void(const std::string&)>& progress,
    const std::string& label,
    int64_t completed,
    int64_t total,
    int64_t bytesPerSec,
    int activeConns) {
    if (control && control->onProgress) {
        control->onProgress(TransferProgress{label, completed, total, bytesPerSec, activeConns});
    }
    if (progress) {
        progress("下载" + label + "：" + std::to_string(completed / 1048576) + " / " + std::to_string(total / 1048576) + " MiB");
    }
}

} // namespace

RangedDownloadResult RangedDownloader::Download(
    const std::vector<std::string>& urls,
    const std::filesystem::path& destination,
    const std::function<void(const std::string&)>& progress,
    const std::string& label,
    const std::string& userAgent,
    int connections,
    TransferControl* control) {
    if (connections < 1 || connections > 64) throw std::out_of_range("connections");
    auto ordered = AriaSession::OrderMediaUrls(urls);
    if (ordered.empty()) throw std::invalid_argument("媒体地址列表为空。");

    const std::atomic<bool>* cancel = control ? &control->CancelFlag() : nullptr;
    if (control) control->WaitIfPaused();
    if (cancel && cancel->load()) throw std::runtime_error("已取消");

    // 1. Closed-range 1-byte probe: compatible with both bilivideo.com (rejects non-Range with 567)
    //    and akamaized.net (rejects non-Range and open "bytes=0-" with 403).
    int64_t totalBytes = -1;
    std::vector<std::string> workingUrls;
    std::string lastError = "下载失败";

    for (size_t i = 0; i < ordered.size(); ++i) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        HttpRequest req;
        req.method = "GET";
        req.url = ordered[i];
        req.userAgent = userAgent;
        req.referer = "https://www.bilibili.com/";
        req.extraHeaders = {
            {"Origin", "https://www.bilibili.com"},
            {"Accept", "*/*"},
            {"Range", "bytes=0-0"},
        };
        req.followRedirects = true;
        req.autoDecompress = false;
        req.useSharedSession = true;
        req.connectTimeoutMs = 15000;
        req.receiveTimeoutMs = 15000;
        req.maxBodyBytes = 65536;

        try {
            auto resp = HttpClient::Send(req, cancel);
            if (resp.statusCode == 206) {
                ContentRangeInfo cr;
                if (ParseContentRange(resp.contentRange, cr) && cr.start == 0 && cr.total > 0) {
                    totalBytes = cr.total;
                    workingUrls.push_back(ordered[i]);
                    for (size_t j = 0; j < ordered.size(); ++j) {
                        if (j != i) workingUrls.push_back(ordered[j]);
                    }
                    break;
                }
                lastError = "服务器返回了无效的 Content-Range。";
            } else if (resp.statusCode == 200) {
                // Server does not honor Range requests; let AriaSession handle it.
                return RangedDownloadResult::FallbackRequired;
            } else {
                lastError = "The response status is not successful. status=" + std::to_string(resp.statusCode);
            }
        } catch (const std::exception& ex) {
            if (cancel && cancel->load()) throw;
            lastError = ex.what();
        }
    }

    if (totalBytes <= 0 || workingUrls.empty()) {
        throw std::runtime_error(lastError);
    }

    struct Chunk {
        int64_t start = 0;
        int64_t end = 0;
        int attempts = 0;
    };

    std::deque<Chunk> pendingChunks;
    for (int64_t pos = 0; pos < totalBytes; pos += kChunkSize) {
        int64_t end = std::min<int64_t>(pos + kChunkSize - 1, totalBytes - 1);
        pendingChunks.push_back(Chunk{pos, end, 0});
    }

    PreallocateFile(destination, totalBytes);

    bool completed = false;
    struct CleanupGuard {
        const std::filesystem::path& path;
        bool& done;
        ~CleanupGuard() {
            if (!done) {
                std::error_code ec;
                std::filesystem::remove(path, ec);
            }
        }
    } cleanupGuard{destination, completed};

    int maxWorkers = std::min<int>(std::clamp(connections, 1, 16), static_cast<int>(pendingChunks.size()));
    std::mutex queueMu;
    std::atomic<int64_t> completedBytes{0};
    std::atomic<int> activeWorkers{0};
    std::atomic<int> runningThreads{0};
    std::atomic<bool> abortWorkers{false};
    std::atomic<int64_t> lastDataMs{UnixNowMillis()};
    std::mutex errMu;
    std::string fatalError;

    auto setFatalError = [&](const std::string& msg) {
        {
            std::lock_guard lock(errMu);
            if (fatalError.empty()) fatalError = msg;
        }
        abortWorkers.store(true);
    };

    // Speed rolling window sample
    int64_t sampleTimeMs = UnixNowMillis();
    int64_t sampleBytes = 0;
    int64_t currentSpeed = 0;

    EmitProgress(control, progress, label, 0, totalBytes, 0, 0);

    // Coordinator loop: ONLY this thread may call control->WaitIfPaused(),
    // so MediaDownload::InSlot's pausedWaitHook_ releases/re-acquires the slot once.
    for (;;) {
        if (control) control->WaitIfPaused();
        if (cancel && cancel->load()) throw std::runtime_error("已取消");

        int remainingCount = 0;
        {
            std::lock_guard lock(queueMu);
            remainingCount = static_cast<int>(pendingChunks.size());
        }
        if (remainingCount == 0) break;

        int workerCount = std::min(maxWorkers, remainingCount);
        abortWorkers.store(false);
        runningThreads.store(workerCount);
        lastDataMs.store(UnixNowMillis());
        sampleTimeMs = UnixNowMillis();
        sampleBytes = completedBytes.load();

        std::vector<std::thread> workers;
        workers.reserve(static_cast<size_t>(workerCount));

        for (int wi = 0; wi < workerCount; ++wi) {
            workers.emplace_back([&, wi] {
                struct ThreadExitGuard {
                    std::atomic<int>& count;
                    ~ThreadExitGuard() { --count; }
                } exitGuard{runningThreads};

                FileHandle fh(CreateFileW(
                    destination.c_str(),
                    GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr,
                    OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL,
                    nullptr));
                if (!fh.Valid()) {
                    setFatalError("无法写入临时下载文件 (Win32 " + std::to_string(GetLastError()) + ")");
                    return;
                }

                for (;;) {
                    if (abortWorkers.load() || (cancel && cancel->load()) || (control && control->IsPaused())) {
                        break;
                    }
                    Chunk chunk;
                    {
                        std::lock_guard lock(queueMu);
                        if (pendingChunks.empty()) break;
                        chunk = pendingChunks.front();
                        pendingChunks.pop_front();
                    }

                    int64_t expectedLen = chunk.end - chunk.start + 1;
                    int64_t chunkWritten = 0;
                    bool needSeek = true;
                    bool writeFailed = false;
                    int status = 0;
                    std::string errMsg;
                    std::string contentRange;
                    std::optional<int64_t> contentLen;

                    // Prefer verified workingUrls[0] on first try; rotate across mirrors on retries.
                    size_t mirrorIdx = (chunk.attempts == 0)
                        ? 0
                        : (static_cast<size_t>(chunk.attempts) % workingUrls.size());
                    std::string url = workingUrls[mirrorIdx];

                    HttpRequest req;
                    req.method = "GET";
                    req.url = url;
                    req.userAgent = userAgent;
                    req.referer = "https://www.bilibili.com/";
                    req.extraHeaders = {
                        {"Origin", "https://www.bilibili.com"},
                        {"Accept", "*/*"},
                        {"Range", "bytes=" + std::to_string(chunk.start) + "-" + std::to_string(chunk.end)},
                    };
                    req.followRedirects = true;
                    req.autoDecompress = false;
                    req.useSharedSession = true;
                    req.connectTimeoutMs = 15000;
                    req.receiveTimeoutMs = 30000;

                    ++activeWorkers;
                    try {
                        status = HttpClient::StreamGet(
                            req,
                            [&](const uint8_t* data, size_t len, std::optional<int64_t>) -> bool {
                                if (abortWorkers.load() || (cancel && cancel->load()) || (control && control->IsPaused())) {
                                    return false;
                                }
                                if (chunkWritten + static_cast<int64_t>(len) > expectedLen) {
                                    writeFailed = true;
                                    errMsg = "服务器返回的字节数超出请求范围。";
                                    return false;
                                }
                                if (!WriteAllAtOffset(fh.h, chunk.start + chunkWritten, data, len, needSeek)) {
                                    writeFailed = true;
                                    errMsg = "写入下载文件失败 (Win32 " + std::to_string(GetLastError()) + ")";
                                    return false;
                                }
                                chunkWritten += static_cast<int64_t>(len);
                                completedBytes.fetch_add(static_cast<int64_t>(len));
                                lastDataMs.store(UnixNowMillis());
                                return true;
                            },
                            cancel,
                            &contentLen,
                            nullptr,
                            &contentRange);
                    } catch (const std::exception& ex) {
                        errMsg = ex.what();
                    }
                    --activeWorkers;

                    // Pause requested: return chunk intact to the front of queue and exit worker cleanly.
                    if ((control && control->IsPaused()) && !(cancel && cancel->load())) {
                        completedBytes.fetch_sub(chunkWritten);
                        std::lock_guard lock(queueMu);
                        pendingChunks.push_front(chunk);
                        break;
                    }
                    if (abortWorkers.load() || (cancel && cancel->load())) {
                        completedBytes.fetch_sub(chunkWritten);
                        break;
                    }

                    bool rangeOk = false;
                    if (!writeFailed && errMsg.empty()) {
                        if (status == 206) {
                            ContentRangeInfo cr;
                            bool crValid = contentRange.empty() || (ParseContentRange(contentRange, cr) && cr.start == chunk.start && cr.total == totalBytes);
                            rangeOk = crValid && (chunkWritten == expectedLen);
                        } else if (status == 200 && chunk.start == 0 && chunkWritten == totalBytes && expectedLen == totalBytes) {
                            rangeOk = true;
                        }
                    }

                    if (rangeOk) {
                        continue;
                    }

                    completedBytes.fetch_sub(chunkWritten);
                    if (errMsg.empty()) {
                        if (status != 206 && status != 200 && status != 0) {
                            errMsg = "The response status is not successful. status=" + std::to_string(status);
                        } else {
                            errMsg = "分片下载不完整。";
                        }
                    }

                    ++chunk.attempts;
                    if (chunk.attempts < kMaxChunkAttempts && !(cancel && cancel->load()) && !abortWorkers.load()) {
                        int delayMs = std::min(4000, 400 * chunk.attempts);
                        int waited = 0;
                        while (waited < delayMs && !abortWorkers.load() && !(cancel && cancel->load()) && !(control && control->IsPaused())) {
                            int step = std::min(50, delayMs - waited);
                            std::this_thread::sleep_for(std::chrono::milliseconds(step));
                            waited += step;
                        }
                        if (cancel && cancel->load()) break;
                        if (control && control->IsPaused()) {
                            std::lock_guard lock(queueMu);
                            pendingChunks.push_front(chunk);
                            break;
                        }
                        std::lock_guard lock(queueMu);
                        pendingChunks.push_back(chunk);
                    } else {
                        setFatalError(errMsg);
                        break;
                    }
                }
            });
        }

        // Coordinator progress & stall monitor while workers execute
        while (runningThreads.load() > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (cancel && cancel->load()) {
                abortWorkers.store(true);
            }
            int64_t nowMs = UnixNowMillis();
            int64_t done = std::max<int64_t>(0, completedBytes.load());
            int64_t dt = nowMs - sampleTimeMs;
            if (dt >= 500) {
                int64_t delta = std::max<int64_t>(0, done - sampleBytes);
                currentSpeed = (delta * 1000) / dt;
                sampleTimeMs = nowMs;
                sampleBytes = done;
            }
            if (!(control && control->IsPaused()) && !(cancel && cancel->load()) &&
                nowMs - lastDataMs.load() > kStallTimeoutMs) {
                setFatalError("下载长时间没有进度，请检查网络后重试。");
            }
            EmitProgress(control, progress, label, std::min(done, totalBytes), totalBytes, currentSpeed, activeWorkers.load());
        }

        for (auto& t : workers) {
            if (t.joinable()) t.join();
        }

        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        std::string errCopy;
        {
            std::lock_guard lock(errMu);
            errCopy = fatalError;
        }
        if (!errCopy.empty()) throw std::runtime_error(errCopy);
        if (control && control->IsPaused()) continue;

        std::lock_guard lock(queueMu);
        if (pendingChunks.empty()) break;
    }

    std::error_code szEc;
    uintmax_t actualSize = std::filesystem::file_size(destination, szEc);
    if (szEc || actualSize != static_cast<uintmax_t>(totalBytes)) {
        throw std::runtime_error("下载文件大小校验失败。");
    }

    completed = true;
    EmitProgress(control, progress, label, totalBytes, totalBytes, currentSpeed, 0);
    return RangedDownloadResult::Completed;
}

} // namespace bili
