#include "core/live_replay.hpp"
#include "core/http_client.hpp"
#include "core/live_hls.hpp"
#include "core/utf8.hpp"

#include <json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

namespace bili {

namespace {

constexpr size_t kMaxApiBytes = 8 * 1024 * 1024;
constexpr size_t kMaxVodPlaylistBytes = 8 * 1024 * 1024;
constexpr size_t kMaxVodInitBytes = 4 * 1024 * 1024;
constexpr size_t kMaxVodSegmentBytes = 64 * 1024 * 1024;
constexpr int kVodConcurrency = 4;
constexpr size_t kMaxVodPrefetchAhead = 12;

bool IsCanceled(const std::atomic<bool>* cancel) {
    return cancel && cancel->load();
}

void SleepCancelableMs(int ms, const std::atomic<bool>* cancel) {
    int elapsed = 0;
    while (elapsed < ms) {
        if (IsCanceled(cancel)) return;
        int step = std::min(100, ms - elapsed);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        elapsed += step;
    }
}

bool IsRedirectStatus(int code) {
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

bool ShouldSendCookieHost(const std::string& url) {
    auto parsed = HttpClient::ParseUrl(url);
    if (!parsed) return false;
    std::string host = ToLowerAscii(parsed->host);
    return host == "bilibili.com" || EndsWith(host, ".bilibili.com") ||
           host == "127.0.0.1" || host == "localhost" || host == "::1" || host == "[::1]";
}

std::string NormalizeApiBase(const std::string& base) {
    std::string out = Trim(base);
    if (out.empty()) out = "https://api.live.bilibili.com";
    while (!out.empty() && out.back() == '/') out.pop_back();
    return out;
}

int64_t JsonToInt64(const nlohmann::json& j, const char* key, int64_t fallback = 0) {
    if (!j.contains(key) || j[key].is_null()) return fallback;
    const auto& v = j[key];
    if (v.is_number_integer()) return v.get<int64_t>();
    if (v.is_number_unsigned()) return static_cast<int64_t>(v.get<uint64_t>());
    if (v.is_string()) {
        try { return std::stoll(Trim(v.get<std::string>())); } catch (...) {}
    }
    return fallback;
}

std::string JsonToString(const nlohmann::json& j, const char* key, const std::string& fallback = "") {
    if (!j.contains(key) || j[key].is_null()) return fallback;
    const auto& v = j[key];
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<int64_t>());
    if (v.is_number_unsigned()) return std::to_string(v.get<uint64_t>());
    return fallback;
}

HttpResponse SendWithRedirects(
    const std::string& startUrl,
    const LiveReplayConfig& cfg,
    const std::string& referer,
    const std::string& origin,
    size_t maxBodyBytes,
    bool autoDecompress,
    std::string& effectiveUrl,
    const std::atomic<bool>* cancel) {
    std::string current = startUrl;
    effectiveUrl = current;
    HttpResponse resp;
    for (int hop = 0; hop < 6; ++hop) {
        if (IsCanceled(cancel)) throw std::runtime_error("已取消");
        HttpRequest req;
        req.url = current;
        req.userAgent = cfg.userAgent;
        req.referer = referer;
        if (ShouldSendCookieHost(current)) {
            if (!cfg.cookie.empty()) req.cookie = cfg.cookie;
            if (!origin.empty()) req.extraHeaders.emplace_back("Origin", origin);
        }
        req.followRedirects = false;
        req.autoDecompress = autoDecompress;
        req.maxBodyBytes = maxBodyBytes;
        req.connectTimeoutMs = 15000;
        req.receiveTimeoutMs = 30000;
        resp = HttpClient::Send(req, cancel);
        if (IsRedirectStatus(resp.statusCode) && !resp.location.empty()) {
            current = HttpClient::ResolveRelativeUrl(current, resp.location);
            effectiveUrl = current;
            continue;
        }
        effectiveUrl = current;
        return resp;
    }
    return resp;
}

void RemoveFileQuietly(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::remove(p, ec);
}

void DownloadDirectFileWithFallback(
    const LiveReplayConfig& cfg,
    const std::vector<std::string>& urls,
    const std::string& referer,
    const std::filesystem::path& destination,
    const std::function<void(const LiveReplayDownloadProgress&)>& onProgress,
    const std::atomic<bool>* cancel) {
    if (urls.empty()) throw std::runtime_error("云端回放未返回下载地址。");
    if (!destination.parent_path().empty()) {
        std::filesystem::create_directories(destination.parent_path());
    }
    auto partPath = PathFromUtf8(PathToUtf8(destination) + ".part");
    std::string lastError = "下载失败";

    for (const auto& url : urls) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (IsCanceled(cancel)) {
                RemoveFileQuietly(partPath);
                throw std::runtime_error("已取消");
            }
            RemoveFileQuietly(partPath);
            std::ofstream out(partPath, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) {
                throw std::runtime_error("无法创建下载文件：" + PathToUtf8(destination));
            }
            uint64_t received = 0;
            uint64_t totalExpected = 0;
            auto lastEmit = std::chrono::steady_clock::now() - std::chrono::seconds(1);
            bool ioError = false;
            int status = 0;
            try {
                HttpRequest req;
                req.url = url;
                req.userAgent = cfg.userAgent;
                req.referer = referer;
                if (ShouldSendCookieHost(url) && !cfg.cookie.empty()) req.cookie = cfg.cookie;
                req.followRedirects = true;
                req.autoDecompress = false;
                req.connectTimeoutMs = 15000;
                req.receiveTimeoutMs = 60000;
                std::optional<int64_t> contentLen;
                status = HttpClient::StreamGet(
                    req,
                    [&](const uint8_t* data, size_t len, std::optional<int64_t> cl) -> bool {
                        if (IsCanceled(cancel)) return false;
                        if (cl && *cl > 0) totalExpected = static_cast<uint64_t>(*cl);
                        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
                        if (!out.good()) {
                            ioError = true;
                            return false;
                        }
                        received += len;
                        if (onProgress) {
                            auto now = std::chrono::steady_clock::now();
                            if ((now - lastEmit) >= std::chrono::milliseconds(250)) {
                                lastEmit = now;
                                LiveReplayDownloadProgress prog;
                                prog.phase = "downloading";
                                prog.downloadedBytes = received;
                                prog.totalBytes = totalExpected;
                                onProgress(prog);
                            }
                        }
                        return true;
                    },
                    cancel,
                    &contentLen);
            } catch (const std::exception& ex) {
                lastError = ex.what();
                out.close();
                RemoveFileQuietly(partPath);
                if (IsCanceled(cancel)) throw;
                SleepCancelableMs(500 * (attempt + 1), cancel);
                continue;
            }
            out.flush();
            out.close();
            if (IsCanceled(cancel)) {
                RemoveFileQuietly(partPath);
                throw std::runtime_error("已取消");
            }
            if (ioError) {
                RemoveFileQuietly(partPath);
                throw std::runtime_error("写入文件失败：" + PathToUtf8(destination));
            }
            if (status >= 200 && status < 300 && received > 0 &&
                (totalExpected == 0 || received >= totalExpected)) {
                std::error_code ec;
                std::filesystem::remove(destination, ec);
                ec.clear();
                std::filesystem::rename(partPath, destination, ec);
                if (ec) {
                    RemoveFileQuietly(partPath);
                    throw std::runtime_error("保存下载文件失败：" + ec.message());
                }
                if (onProgress) {
                    LiveReplayDownloadProgress prog;
                    prog.phase = "downloading";
                    prog.downloadedBytes = received;
                    prog.totalBytes = totalExpected > 0 ? totalExpected : received;
                    onProgress(prog);
                }
                return;
            }
            RemoveFileQuietly(partPath);
            lastError = "HTTP " + std::to_string(status);
            SleepCancelableMs(500 * (attempt + 1), cancel);
        }
    }
    throw std::runtime_error("云端回放下载失败：" + lastError);
}

std::filesystem::path DownloadVodPlaylistSegments(
    const LiveReplayConfig& cfg,
    const HlsMediaPlaylist& pl,
    const std::vector<uint8_t>& initBytes,
    const std::filesystem::path& destination,
    const std::function<void(const LiveReplayDownloadProgress&)>& onProgress,
    const std::atomic<bool>* cancel) {
    if (pl.segments.empty()) throw std::runtime_error("回放视频流没有可用分片。");
    if (!destination.parent_path().empty()) {
        std::filesystem::create_directories(destination.parent_path());
    }
    auto partPath = PathFromUtf8(PathToUtf8(destination) + ".part");
    RemoveFileQuietly(partPath);

    std::ofstream out(partPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        throw std::runtime_error("无法创建回放文件：" + PathToUtf8(destination));
    }

    Fmp4Rebaser rebaser;
    uint64_t writtenBytes = 0;
    if (pl.isFmp4 && !initBytes.empty()) {
        rebaser.LoadInitSegment(initBytes.data(), initBytes.size());
        out.write(reinterpret_cast<const char*>(initBytes.data()),
                  static_cast<std::streamsize>(initBytes.size()));
        if (!out.good()) {
            out.close();
            RemoveFileQuietly(partPath);
            throw std::runtime_error("写入初始化分片失败。");
        }
        writtenBytes += initBytes.size();
    }

    struct SegResult {
        bool ok = false;
        std::string error;
        std::vector<uint8_t> data;
    };

    const size_t totalSegs = pl.segments.size();
    std::mutex mu;
    std::condition_variable cvSpace;
    std::condition_variable cvReady;
    std::map<size_t, SegResult> readyBuf;
    size_t nextFetch = 0;
    size_t nextWrite = 0;
    std::atomic<bool> abortFlag{false};

    auto workerFn = [&]() {
        struct WakeWriterGuard {
            std::condition_variable& cv;
            ~WakeWriterGuard() { cv.notify_all(); }
        } wakeGuard{cvReady};

        while (!abortFlag.load() && !IsCanceled(cancel)) {
            size_t idx = 0;
            {
                std::unique_lock lock(mu);
                auto spacePred = [&]() {
                    return abortFlag.load() || IsCanceled(cancel) ||
                           nextFetch >= totalSegs ||
                           (nextFetch - nextWrite) < kMaxVodPrefetchAhead;
                };
                while (!cvSpace.wait_for(lock, std::chrono::milliseconds(100), spacePred)) {}
                if (abortFlag.load() || IsCanceled(cancel) || nextFetch >= totalSegs) return;
                idx = nextFetch++;
            }

            SegResult res;
            const std::string& segUrl = pl.segments[idx].uri;
            for (int attempt = 0; attempt < 3; ++attempt) {
                if (abortFlag.load() || IsCanceled(cancel)) break;
                try {
                    std::string eff;
                    auto resp = SendWithRedirects(
                        segUrl, cfg, "https://live.bilibili.com/", "https://live.bilibili.com",
                        kMaxVodSegmentBytes, false, eff, cancel);
                    if (resp.statusCode == 200 && !resp.body.empty()) {
                        res.ok = true;
                        res.data.assign(
                            reinterpret_cast<const uint8_t*>(resp.body.data()),
                            reinterpret_cast<const uint8_t*>(resp.body.data()) + resp.body.size());
                        break;
                    }
                    res.error = "HTTP " + std::to_string(resp.statusCode);
                    if (resp.statusCode == 403 || resp.statusCode == 404 || resp.statusCode == 410) {
                        break;
                    }
                } catch (const std::exception& ex) {
                    res.error = ex.what();
                    if (IsCanceled(cancel)) break;
                }
                SleepCancelableMs(300 * (attempt + 1), cancel);
            }

            {
                std::lock_guard lock(mu);
                readyBuf.emplace(idx, std::move(res));
            }
            cvReady.notify_all();
        }
    };

    int numWorkers = static_cast<int>(std::min<size_t>(kVodConcurrency, totalSegs));
    std::vector<std::thread> workers;
    workers.reserve(numWorkers);
    for (int i = 0; i < numWorkers; ++i) workers.emplace_back(workerFn);

    auto joinWorkers = [&]() {
        abortFlag.store(true);
        cvSpace.notify_all();
        cvReady.notify_all();
        for (auto& w : workers) {
            if (w.joinable()) w.join();
        }
    };

    std::string writeError;
    auto lastEmit = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    while (nextWrite < totalSegs && !IsCanceled(cancel)) {
        SegResult seg;
        {
            std::unique_lock lock(mu);
            auto readyPred = [&]() {
                return IsCanceled(cancel) || readyBuf.contains(nextWrite);
            };
            while (!cvReady.wait_for(lock, std::chrono::milliseconds(100), readyPred)) {}
            if (IsCanceled(cancel)) break;
            auto it = readyBuf.find(nextWrite);
            seg = std::move(it->second);
            readyBuf.erase(it);
            ++nextWrite;
        }
        cvSpace.notify_all();

        if (!seg.ok || seg.data.empty()) {
            writeError = seg.error.empty() ? "分片下载失败" : seg.error;
            abortFlag.store(true);
            break;
        }

        if (pl.isFmp4) {
            auto processed = rebaser.ProcessSegment(seg.data.data(), seg.data.size());
            out.write(reinterpret_cast<const char*>(processed.data()),
                      static_cast<std::streamsize>(processed.size()));
            writtenBytes += processed.size();
        } else {
            out.write(reinterpret_cast<const char*>(seg.data.data()),
                      static_cast<std::streamsize>(seg.data.size()));
            writtenBytes += seg.data.size();
        }
        if (!out.good()) {
            writeError = "写入回放分片失败";
            abortFlag.store(true);
            break;
        }
        if ((nextWrite & 7) == 0) out.flush();

        if (onProgress) {
            auto now = std::chrono::steady_clock::now();
            if (nextWrite == totalSegs || (now - lastEmit) >= std::chrono::milliseconds(200)) {
                lastEmit = now;
                LiveReplayDownloadProgress prog;
                prog.phase = "slice";
                prog.downloadedSegments = static_cast<int>(nextWrite);
                prog.totalSegments = static_cast<int>(totalSegs);
                prog.downloadedBytes = writtenBytes;
                onProgress(prog);
            }
        }
    }

    joinWorkers();
    out.flush();
    out.close();

    if (IsCanceled(cancel)) {
        RemoveFileQuietly(partPath);
        throw std::runtime_error("已取消");
    }
    if (!writeError.empty()) {
        RemoveFileQuietly(partPath);
        throw std::runtime_error("下载云端回放分片失败：" + writeError);
    }

    std::error_code ec;
    std::filesystem::remove(destination, ec);
    ec.clear();
    std::filesystem::rename(partPath, destination, ec);
    if (ec) {
        RemoveFileQuietly(partPath);
        throw std::runtime_error("保存回放文件失败：" + ec.message());
    }
    return destination;
}

} // namespace

std::string LiveReplayClient::ExtractCookieValue(const std::string& cookie, std::string_view name) {
    if (cookie.empty() || name.empty()) return {};
    for (const auto& part : Split(cookie, ';', true)) {
        std::string trimmed = Trim(part);
        auto eq = trimmed.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(std::string_view(trimmed).substr(0, eq));
        if (key == name) {
            return Trim(std::string_view(trimmed).substr(eq + 1));
        }
    }
    return {};
}

LiveReplayListResult LiveReplayClient::ParseReplayListJson(const std::string& jsonBody, bool isOwnRoom, int64_t anchorUid) {
    LiveReplayListResult res;
    res.isOwnRoom = isOwnRoom;
    nlohmann::json root;
    try {
        root = nlohmann::json::parse(jsonBody);
    } catch (...) {
        res.status = LiveReplayAuthStatus::ApiError;
        res.message = "接口返回的数据格式无效。";
        return res;
    }

    int code = root.value("code", -1);
    res.apiCode = code;
    res.message = JsonToString(root, "message", "");
    if (code == -101) {
        res.status = LiveReplayAuthStatus::NotLoggedIn;
        return res;
    }
    if (code == 301) {
        res.status = LiveReplayAuthStatus::NoPermission;
        return res;
    }
    if (code != 0) {
        res.status = LiveReplayAuthStatus::ApiError;
        return res;
    }

    res.status = LiveReplayAuthStatus::Ok;
    if (!root.contains("data") || !root["data"].is_object()) return res;
    const auto& data = root["data"];
    if (!data.contains("replay_info") || !data["replay_info"].is_array()) return res;

    for (const auto& item : data["replay_info"]) {
        if (!item.is_object()) continue;
        LiveReplayEntry e;
        e.replayId = JsonToInt64(item, "replay_id");
        e.roomId = static_cast<int>(JsonToInt64(item, "room_id"));
        e.anchorUid = anchorUid;
        e.liveKey = JsonToString(item, "live_key");
        e.startTime = JsonToInt64(item, "start_time");
        e.endTime = JsonToInt64(item, "end_time");
        e.isOwnRoom = isOwnRoom;

        if (item.contains("live_info") && item["live_info"].is_object()) {
            const auto& li = item["live_info"];
            e.title = JsonToString(li, "title");
            e.cover = JsonToString(li, "cover");
            if (e.startTime <= 0) e.startTime = JsonToInt64(li, "live_time");
        }
        if (item.contains("video_info") && item["video_info"].is_object()) {
            const auto& vi = item["video_info"];
            e.replayStatus = static_cast<int>(JsonToInt64(vi, "replay_status"));
            e.durationSec = JsonToInt64(vi, "duration");
            e.downloadUrl = JsonToString(vi, "download_url");
        }
        if (e.durationSec <= 0 && e.endTime > e.startTime && e.startTime > 0) {
            e.durationSec = e.endTime - e.startTime;
        }
        if (item.contains("alarm_info") && item["alarm_info"].is_object()) {
            const auto& ai = item["alarm_info"];
            e.alarmCode = static_cast<int>(JsonToInt64(ai, "code"));
            e.alarmMessage = JsonToString(ai, "message");
        }
        res.entries.push_back(std::move(e));
    }
    return res;
}

std::vector<LiveReplaySliceStream> LiveReplayClient::ParseSliceStreamsJson(
    const std::string& jsonBody,
    LiveReplayAuthStatus* outStatus,
    std::string* outMessage) {
    std::vector<LiveReplaySliceStream> out;
    nlohmann::json root;
    try {
        root = nlohmann::json::parse(jsonBody);
    } catch (...) {
        if (outStatus) *outStatus = LiveReplayAuthStatus::ApiError;
        if (outMessage) *outMessage = "接口返回的数据格式无效。";
        return out;
    }

    int code = root.value("code", -1);
    std::string msg = JsonToString(root, "message", "");
    if (outMessage) *outMessage = msg;
    if (code == -101) {
        if (outStatus) *outStatus = LiveReplayAuthStatus::NotLoggedIn;
        return out;
    }
    if (code == 301) {
        if (outStatus) *outStatus = LiveReplayAuthStatus::NoPermission;
        return out;
    }
    if (code != 0) {
        if (outStatus) *outStatus = LiveReplayAuthStatus::ApiError;
        return out;
    }
    if (outStatus) *outStatus = LiveReplayAuthStatus::Ok;
    if (!root.contains("data") || !root["data"].is_object()) return out;
    const auto& data = root["data"];
    if (!data.contains("list") || !data["list"].is_array()) return out;

    for (const auto& item : data["list"]) {
        if (!item.is_object()) continue;
        LiveReplaySliceStream s;
        s.startTime = JsonToInt64(item, "start_time");
        s.endTime = JsonToInt64(item, "end_time");
        s.streamUrl = Trim(JsonToString(item, "stream"));
        s.type = static_cast<int>(JsonToInt64(item, "type"));
        if (!s.streamUrl.empty()) {
            out.push_back(std::move(s));
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const LiveReplaySliceStream& a, const LiveReplaySliceStream& b) {
        return a.startTime < b.startTime;
    });
    return out;
}

LiveReplayDownloadInfo LiveReplayClient::ParseAnchorDownloadJson(
    const std::string& jsonBody,
    int* outApiCode,
    std::string* outApiMessage) {
    LiveReplayDownloadInfo info;
    nlohmann::json root;
    try {
        root = nlohmann::json::parse(jsonBody);
    } catch (...) {
        if (outApiCode) *outApiCode = -1;
        if (outApiMessage) *outApiMessage = "接口返回的数据格式无效。";
        return info;
    }

    int code = root.value("code", -1);
    std::string msg = JsonToString(root, "message", "");
    if (outApiCode) *outApiCode = code;
    if (outApiMessage) *outApiMessage = msg;
    if (code != 0 || !root.contains("data") || !root["data"].is_object()) return info;

    const auto& data = root["data"];
    if (data.contains("record") && data["record"].is_object()) {
        const auto& rec = data["record"];
        info.status = static_cast<int>(JsonToInt64(rec, "status"));
        info.estimatedTime = JsonToInt64(rec, "estimated_time");
        info.currentTime = JsonToInt64(rec, "current_time");
        info.mergeTime = JsonToInt64(rec, "merge_time");
        info.toast = JsonToString(rec, "toast");
    }

    std::set<std::string> seen;
    auto pushUrl = [&](const std::string& raw) {
        std::string u = Trim(raw);
        if (!u.empty() && seen.insert(u).second) {
            info.urls.push_back(std::move(u));
        }
    };
    if (data.contains("download_url_list") && data["download_url_list"].is_array()) {
        for (const auto& v : data["download_url_list"]) {
            if (v.is_string()) pushUrl(v.get<std::string>());
        }
    }
    pushUrl(JsonToString(data, "download_url"));
    return info;
}

std::optional<LiveReplayDownloadInfo> LiveReplayClient::ParseUidRecordStatusJson(
    const std::string& jsonBody,
    int64_t targetRecordId) {
    nlohmann::json root;
    try {
        root = nlohmann::json::parse(jsonBody);
    } catch (...) {
        return std::nullopt;
    }
    if (root.value("code", -1) != 0 || !root.contains("data") || !root["data"].is_object()) {
        return std::nullopt;
    }
    const auto& data = root["data"];
    if (!data.contains("list") || !data["list"].is_array()) return std::nullopt;

    for (const auto& rec : data["list"]) {
        if (!rec.is_object()) continue;
        if (JsonToInt64(rec, "record_id") != targetRecordId) continue;
        LiveReplayDownloadInfo info;
        info.status = static_cast<int>(JsonToInt64(rec, "status"));
        info.estimatedTime = JsonToInt64(rec, "estimated_time");
        info.currentTime = JsonToInt64(rec, "current_time");
        info.mergeTime = JsonToInt64(rec, "merge_time");
        info.toast = JsonToString(rec, "toast");
        return info;
    }
    return std::nullopt;
}

std::optional<LiveReplayEntry> LiveReplayClient::MatchReplayForSession(
    const std::vector<LiveReplayEntry>& entries,
    int roomId,
    int64_t liveTimeUnix) {
    if (liveTimeUnix <= 0) return std::nullopt;
    const LiveReplayEntry* best = nullptr;
    int64_t bestDiff = 0;

    for (const auto& e : entries) {
        if (e.liveKey.empty()) continue;
        if (roomId > 0 && e.roomId > 0 && e.roomId != roomId) continue;
        int64_t diff = std::abs(e.startTime - liveTimeUnix);
        bool withinStart = (diff <= 300);
        bool overlaps = (e.startTime <= liveTimeUnix + 120 && e.endTime > liveTimeUnix);
        if (!withinStart && !overlaps) continue;
        if (!best || diff < bestDiff) {
            best = &e;
            bestDiff = diff;
        }
    }
    if (!best) return std::nullopt;
    return *best;
}

LiveReplayListResult LiveReplayClient::ListRoomReplays(
    const LiveReplayConfig& cfg,
    int roomId,
    int64_t anchorUid,
    int timeRange,
    const std::atomic<bool>* cancel) {
    if (ExtractCookieValue(cfg.cookie, "SESSDATA").empty()) {
        LiveReplayListResult res;
        res.status = LiveReplayAuthStatus::NotLoggedIn;
        res.apiCode = -101;
        res.message = "未登录 B 站账号，无法读取云端回放。";
        return res;
    }

    const std::string base = NormalizeApiBase(cfg.apiBaseUrl);
    const std::string dedeUserId = ExtractCookieValue(cfg.cookie, "DedeUserID");

    auto fetchOwn = [&]() -> LiveReplayListResult {
        std::string url = base + "/xlive/app-blink/v1/anchorVideo/AnchorGetReplayList?page=1&page_size=30";
        std::string eff;
        auto resp = SendWithRedirects(url, cfg, "https://link.bilibili.com/", "https://link.bilibili.com",
                                      kMaxApiBytes, true, eff, cancel);
        if (resp.statusCode < 200 || resp.statusCode >= 300) {
            LiveReplayListResult err;
            err.status = LiveReplayAuthStatus::ApiError;
            err.apiCode = resp.statusCode;
            err.message = "HTTP " + std::to_string(resp.statusCode);
            return err;
        }
        auto parsed = ParseReplayListJson(resp.body, true, anchorUid);
        if (parsed.status == LiveReplayAuthStatus::Ok && roomId > 0) {
            std::vector<LiveReplayEntry> filtered;
            for (auto& e : parsed.entries) {
                if (e.roomId == 0 || e.roomId == roomId) {
                    filtered.push_back(std::move(e));
                }
            }
            parsed.entries = std::move(filtered);
        }
        return parsed;
    };

    auto fetchOther = [&]() -> LiveReplayListResult {
        int clampedRange = std::clamp(timeRange, 1, 3);
        std::string url = base + "/xlive/web-room/v1/videoService/GetOtherSliceList?live_uid=" +
                          std::to_string(anchorUid) + "&time_range=" + std::to_string(clampedRange) +
                          "&page=1&page_size=30";
        std::string eff;
        auto resp = SendWithRedirects(url, cfg, "https://live.bilibili.com/", "https://live.bilibili.com",
                                      kMaxApiBytes, true, eff, cancel);
        if (resp.statusCode < 200 || resp.statusCode >= 300) {
            LiveReplayListResult err;
            err.status = LiveReplayAuthStatus::ApiError;
            err.apiCode = resp.statusCode;
            err.message = "HTTP " + std::to_string(resp.statusCode);
            return err;
        }
        return ParseReplayListJson(resp.body, false, anchorUid);
    };

    if (!dedeUserId.empty() && anchorUid > 0 && dedeUserId == std::to_string(anchorUid)) {
        return fetchOwn();
    }
    if (!dedeUserId.empty() && anchorUid > 0) {
        return fetchOther();
    }

    auto ownRes = fetchOwn();
    if (ownRes.status == LiveReplayAuthStatus::Ok && (!ownRes.entries.empty() || anchorUid <= 0)) {
        return ownRes;
    }
    if (anchorUid > 0) {
        return fetchOther();
    }
    return ownRes;
}

std::vector<LiveReplaySliceStream> LiveReplayClient::FetchSliceStreams(
    const LiveReplayConfig& cfg,
    const LiveReplayEntry& entry,
    int64_t startTime,
    int64_t endTime,
    LiveReplayAuthStatus* outStatus,
    std::string* outMessage,
    const std::atomic<bool>* cancel) {
    if (entry.liveKey.empty()) {
        if (outStatus) *outStatus = LiveReplayAuthStatus::ApiError;
        if (outMessage) *outMessage = "回放缺少 live_key。";
        return {};
    }

    const std::string base = NormalizeApiBase(cfg.apiBaseUrl);
    int64_t qStart = startTime > 0 ? startTime : entry.startTime;
    int64_t qEnd = endTime > qStart ? endTime : (entry.endTime > qStart ? entry.endTime : qStart + 1);
    std::string url;
    std::string referer;
    std::string origin;
    if (entry.isOwnRoom) {
        url = base + "/xlive/app-blink/v1/anchorVideo/GetSliceStream?live_key=" + UrlEncode(entry.liveKey) +
              "&start_time=" + std::to_string(qStart) +
              "&end_time=" + std::to_string(qEnd);
        referer = "https://link.bilibili.com/";
        origin = "https://link.bilibili.com";
    } else {
        url = base + "/xlive/web-room/v1/videoService/GetUserSliceStream?live_key=" + UrlEncode(entry.liveKey) +
              "&start_time=" + std::to_string(qStart) +
              "&end_time=" + std::to_string(qEnd) +
              "&live_uid=" + std::to_string(entry.anchorUid);
        referer = "https://live.bilibili.com/";
        origin = "https://live.bilibili.com";
    }

    std::string eff;
    auto resp = SendWithRedirects(url, cfg, referer, origin, kMaxApiBytes, true, eff, cancel);
    if (resp.statusCode < 200 || resp.statusCode >= 300) {
        if (outStatus) *outStatus = LiveReplayAuthStatus::ApiError;
        if (outMessage) *outMessage = "HTTP " + std::to_string(resp.statusCode);
        return {};
    }
    return ParseSliceStreamsJson(resp.body, outStatus, outMessage);
}

std::filesystem::path LiveReplayClient::DownloadVodStreamToFile(
    const LiveReplayConfig& cfg,
    const std::string& streamUrl,
    const std::filesystem::path& outputPathWithoutExt,
    const std::function<void(const LiveReplayDownloadProgress&)>& onProgress,
    const std::atomic<bool>* cancel) {
    if (streamUrl.empty()) throw std::runtime_error("回放视频流地址为空。");

    std::string effUrl;
    auto resp = SendWithRedirects(
        streamUrl, cfg, "https://live.bilibili.com/", "https://live.bilibili.com",
        kMaxVodPlaylistBytes, true, effUrl, cancel);
    if (resp.statusCode < 200 || resp.statusCode >= 300) {
        throw std::runtime_error("获取回放视频流失败：HTTP " + std::to_string(resp.statusCode));
    }

    std::string bodyTrimmed = Trim(resp.body);
    if (!StartsWith(bodyTrimmed, "#EXTM3U")) {
        auto dest = PathFromUtf8(PathToUtf8(outputPathWithoutExt) + ".mp4");
        DownloadDirectFileWithFallback(cfg, {effUrl}, "https://live.bilibili.com/", dest, onProgress, cancel);
        return dest;
    }

    std::string playlistBody = resp.body;
    std::string playlistUrl = effUrl;
    if (playlistBody.find("#EXT-X-STREAM-INF") != std::string::npos) {
        auto variants = ParseHlsMasterPlaylist(playlistBody, playlistUrl);
        if (variants.empty()) {
            throw std::runtime_error("回放主播放列表没有可用清晰度。");
        }
        auto bestIt = std::max_element(variants.begin(), variants.end(),
                                       [](const HlsMasterEntry& a, const HlsMasterEntry& b) {
                                           if (a.bandwidth != b.bandwidth) return a.bandwidth < b.bandwidth;
                                           return a.qn < b.qn;
                                       });
        std::string varEff;
        auto varResp = SendWithRedirects(
            bestIt->url, cfg, "https://live.bilibili.com/", "https://live.bilibili.com",
            kMaxVodPlaylistBytes, true, varEff, cancel);
        if (varResp.statusCode < 200 || varResp.statusCode >= 300 || varResp.body.empty()) {
            throw std::runtime_error("获取回放媒体播放列表失败：HTTP " + std::to_string(varResp.statusCode));
        }
        playlistBody = std::move(varResp.body);
        playlistUrl = std::move(varEff);
    }

    auto pl = ParseHlsMediaPlaylist(playlistBody, playlistUrl);
    if (pl.segments.empty()) {
        throw std::runtime_error("回放播放列表不包含任何视频分片。");
    }

    std::vector<uint8_t> initBytes;
    if (pl.isFmp4 && !pl.initUri.empty()) {
        std::string initEff;
        auto initResp = SendWithRedirects(
            pl.initUri, cfg, "https://live.bilibili.com/", "https://live.bilibili.com",
            kMaxVodInitBytes, false, initEff, cancel);
        if (initResp.statusCode != 200 ||
            !IsValidFmp4Init(reinterpret_cast<const uint8_t*>(initResp.body.data()), initResp.body.size())) {
            throw std::runtime_error("下载回放初始化分片失败。");
        }
        initBytes.assign(
            reinterpret_cast<const uint8_t*>(initResp.body.data()),
            reinterpret_cast<const uint8_t*>(initResp.body.data()) + initResp.body.size());
    }

    std::string ext = pl.isFmp4 ? ".mp4" : ".ts";
    auto dest = PathFromUtf8(PathToUtf8(outputPathWithoutExt) + ext);
    return DownloadVodPlaylistSegments(cfg, pl, initBytes, dest, onProgress, cancel);
}

std::filesystem::path LiveReplayClient::SynthesizeAndDownloadOwnReplayMp4(
    const LiveReplayConfig& cfg,
    const LiveReplayEntry& entry,
    const std::filesystem::path& destinationMp4,
    const std::function<void(const LiveReplayDownloadProgress&)>& onProgress,
    const std::atomic<bool>* cancel) {
    if (!entry.isOwnRoom) {
        throw std::runtime_error("仅支持主播本人直播间合成下载完整 MP4 回放。");
    }
    std::string csrf = ExtractCookieValue(cfg.cookie, "bili_jct");
    if (csrf.empty()) {
        throw std::runtime_error("缺少 bili_jct Cookie，无法请求云端合成回放。");
    }
    if (entry.replayId <= 0 && entry.liveKey.empty()) {
        throw std::runtime_error("回放记录缺少 record_id 和 live_key。");
    }

    const std::string base = NormalizeApiBase(cfg.apiBaseUrl);
    auto requestDownload = [&]() -> LiveReplayDownloadInfo {
        std::string body;
        if (entry.replayId > 0) body += "record_id=" + std::to_string(entry.replayId) + "&";
        if (!entry.liveKey.empty()) body += "live_key=" + UrlEncode(entry.liveKey) + "&";
        body += "csrf=" + UrlEncode(csrf) + "&csrf_token=" + UrlEncode(csrf);

        HttpRequest req;
        req.method = "POST";
        req.url = base + "/xlive/app-blink/v1/anchorVideo/AnchorVideoDownload";
        req.userAgent = cfg.userAgent;
        req.referer = "https://link.bilibili.com/";
        req.contentType = "application/x-www-form-urlencoded";
        req.body = body;
        req.extraHeaders.emplace_back("Origin", "https://link.bilibili.com");
        if (ShouldSendCookieHost(req.url) && !cfg.cookie.empty()) req.cookie = cfg.cookie;
        req.maxBodyBytes = kMaxApiBytes;
        req.connectTimeoutMs = 15000;
        req.receiveTimeoutMs = 30000;
        auto resp = HttpClient::Send(req, cancel);
        if (resp.statusCode < 200 || resp.statusCode >= 300) {
            throw std::runtime_error("请求云端回放下载失败：HTTP " + std::to_string(resp.statusCode));
        }
        int apiCode = 0;
        std::string apiMsg;
        auto info = ParseAnchorDownloadJson(resp.body, &apiCode, &apiMsg);
        if (apiCode != 0) {
            throw std::runtime_error("请求云端回放下载失败：" + (apiMsg.empty() ? ("API " + std::to_string(apiCode)) : apiMsg));
        }
        return info;
    };

    auto info = requestDownload();
    if (info.status == -30) {
        throw std::runtime_error(info.toast.empty() ? "云端回放合成失败。" : info.toast);
    }

    if (info.status != 30 || info.urls.empty()) {
        if (entry.replayId <= 0) {
            throw std::runtime_error("云端回放尚未就绪，且缺少 record_id 无法轮询状态。");
        }
        int pollMs = std::max(50, cfg.synthPollIntervalMs);
        int maxWaitSec = std::max(5, cfg.synthMaxWaitSeconds);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(maxWaitSec);

        while (!IsCanceled(cancel)) {
            if (onProgress) {
                LiveReplayDownloadProgress prog;
                prog.phase = "synthesizing";
                prog.message = "云端合成中…";
                onProgress(prog);
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                throw std::runtime_error("等待云端回放合成超时，请稍后再试。");
            }
            SleepCancelableMs(pollMs, cancel);
            if (IsCanceled(cancel)) throw std::runtime_error("已取消");

            std::string body = "records=" + std::to_string(entry.replayId) +
                               "&csrf=" + UrlEncode(csrf) +
                               "&csrf_token=" + UrlEncode(csrf);
            HttpRequest req;
            req.method = "POST";
            req.url = base + "/xlive/app-blink/v1/anchorVideo/GetAnchorVideoUidRecord";
            req.userAgent = cfg.userAgent;
            req.referer = "https://link.bilibili.com/";
            req.contentType = "application/x-www-form-urlencoded";
            req.body = body;
            req.extraHeaders.emplace_back("Origin", "https://link.bilibili.com");
            if (ShouldSendCookieHost(req.url) && !cfg.cookie.empty()) req.cookie = cfg.cookie;
            req.maxBodyBytes = kMaxApiBytes;
            req.connectTimeoutMs = 15000;
            req.receiveTimeoutMs = 30000;
            auto resp = HttpClient::Send(req, cancel);
            if (resp.statusCode < 200 || resp.statusCode >= 300) continue;

            auto polled = ParseUidRecordStatusJson(resp.body, entry.replayId);
            if (!polled) continue;
            if (polled->status == -30) {
                throw std::runtime_error(polled->toast.empty() ? "云端回放合成失败。" : polled->toast);
            }
            if (polled->status == 30) {
                info = requestDownload();
                if (info.status == -30) {
                    throw std::runtime_error(info.toast.empty() ? "云端回放合成失败。" : info.toast);
                }
                break;
            }
        }
    }

    if (IsCanceled(cancel)) throw std::runtime_error("已取消");
    if (info.urls.empty()) {
        throw std::runtime_error("云端回放未返回下载地址。");
    }

    DownloadDirectFileWithFallback(cfg, info.urls, "https://link.bilibili.com/", destinationMp4, onProgress, cancel);
    return destinationMp4;
}

std::vector<std::filesystem::path> LiveReplayClient::DownloadReplaySlicesOrMp4(
    const LiveReplayConfig& cfg,
    const LiveReplayEntry& entry,
    int64_t startTime,
    int64_t endTime,
    const std::function<std::filesystem::path(int64_t sliceStartUnix, bool isFullMp4)>& makePathNoExt,
    const std::function<void(const LiveReplayDownloadProgress&)>& onProgress,
    const std::atomic<bool>* cancel) {
    int64_t qStart = startTime > 0 ? startTime : entry.startTime;
    int64_t qEnd = endTime > qStart ? endTime : (entry.endTime > qStart ? entry.endTime : qStart + 1);

    LiveReplayAuthStatus sliceStatus = LiveReplayAuthStatus::ApiError;
    std::string sliceMsg;
    std::vector<LiveReplaySliceStream> slices;
    try {
        slices = FetchSliceStreams(cfg, entry, qStart, qEnd, &sliceStatus, &sliceMsg, cancel);
    } catch (const std::exception& ex) {
        if (IsCanceled(cancel)) throw;
        sliceMsg = ex.what();
    }

    std::vector<LiveReplaySliceStream> matched;
    for (const auto& s : slices) {
        bool untimed = (s.startTime <= 0 && s.endTime <= 0);
        bool overlaps = (s.endTime > qStart && s.startTime < qEnd);
        if (untimed || overlaps) {
            matched.push_back(s);
        }
    }

    std::vector<std::filesystem::path> downloaded;
    std::string lastSliceErr;
    for (const auto& s : matched) {
        if (IsCanceled(cancel)) throw std::runtime_error("已取消");
        int64_t ts = s.startTime > 0 ? s.startTime : qStart;
        auto basePath = makePathNoExt(ts, false);
        try {
            auto saved = DownloadVodStreamToFile(cfg, s.streamUrl, basePath, onProgress, cancel);
            downloaded.push_back(std::move(saved));
        } catch (const std::exception& ex) {
            if (IsCanceled(cancel)) throw;
            lastSliceErr = ex.what();
        }
    }

    if (!downloaded.empty()) return downloaded;

    if (entry.isOwnRoom && !ExtractCookieValue(cfg.cookie, "bili_jct").empty()) {
        auto basePath = makePathNoExt(entry.startTime > 0 ? entry.startTime : qStart, true);
        auto destMp4 = PathFromUtf8(PathToUtf8(basePath) + ".mp4");
        auto saved = SynthesizeAndDownloadOwnReplayMp4(cfg, entry, destMp4, onProgress, cancel);
        return {std::move(saved)};
    }

    if (sliceStatus == LiveReplayAuthStatus::NotLoggedIn) {
        throw std::runtime_error("未登录 B 站账号，无法下载云端回放。");
    }
    if (sliceStatus == LiveReplayAuthStatus::NoPermission) {
        throw std::runtime_error("当前账号无权访问该主播的云端回放。");
    }
    if (!lastSliceErr.empty()) {
        throw std::runtime_error(lastSliceErr);
    }
    if (!sliceMsg.empty() && sliceMsg != "0") {
        throw std::runtime_error("暂无可用云端回放片段：" + sliceMsg);
    }
    throw std::runtime_error("暂无可用云端回放片段。");
}

} // namespace bili
