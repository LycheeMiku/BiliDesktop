#include "core/aria2_session.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <json.hpp>
#include <algorithm>
#include <chrono>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

namespace bili {

namespace {

std::atomic<bool> g_sessionForceIpv4{false};

void EnsureWinsock() {
    static std::once_flag once;
    std::call_once(once, [] {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    });
}

int PickFreeLoopbackPort() {
    EnsureWinsock();
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) throw std::runtime_error("无法分配本地端口");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(s);
        throw std::runtime_error("无法绑定本地端口");
    }
    int len = sizeof(addr);
    getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
    int port = ntohs(addr.sin_port);
    closesocket(s);
    return port;
}

bool ProcessExited(HANDLE h) {
    return !h || WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
}

int UrlPriorityTier(const std::string& url) {
    auto parsed = HttpClient::ParseUrl(url);
    if (!parsed) return 2;
    auto host = ToLowerAscii(parsed->host);
    bool isPcdn = host.find("mcdn.bilivideo") != std::string::npos ||
                  host.find("szbdyd.com") != std::string::npos ||
                  host.find(".pcdn.") != std::string::npos ||
                  !parsed->isDefaultPort;
    if (isPcdn) return 2;
    if (EndsWith(host, ".bilivideo.com")) {
        return 0;
    }
    return 1;
}

void CleanupPartialFiles(const std::filesystem::path& directory, const std::string& name) {
    std::error_code ec;
    auto target = directory / PathFromUtf8(name);
    auto ctrl = directory / PathFromUtf8(name + ".aria2");
    std::filesystem::remove(target, ec);
    std::filesystem::remove(ctrl, ec);
}

} // namespace

bool AriaSession::IsPcdnUrl(const std::string& url) {
    return UrlPriorityTier(url) == 2;
}

bool AriaSession::HasGlobalIpv6Route() {
    EnsureWinsock();
    static constexpr const char* kProbes[] = {"2400:3200::1", "2001:4860:4860::8888"};
    for (const char* ip : kProbes) {
        SOCKET s = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) continue;
        sockaddr_in6 addr{};
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(53);
        if (inet_pton(AF_INET6, ip, &addr.sin6_addr) == 1) {
            if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0) {
                closesocket(s);
                return true;
            }
        }
        closesocket(s);
    }
    return false;
}

bool AriaSession::IsIpv6UnreachableError(const std::string& message) {
    auto low = ToLowerAscii(message);
    return low.find("unreachable network") != std::string::npos ||
           low.find("network is unreachable") != std::string::npos ||
           low.find("wsaenetunreach") != std::string::npos ||
           low.find("address family not supported") != std::string::npos ||
           low.find("no route to host") != std::string::npos;
}

void AriaSession::ForceIpv4ForSession() {
    g_sessionForceIpv4.store(true);
}

std::vector<std::string> AriaSession::OrderMediaUrls(const std::vector<std::string>& urls) {
    std::vector<std::string> tier0, tier1, tier2;
    std::set<std::string> seen;
    for (const auto& u : urls) {
        if (u.empty() || !seen.insert(u).second) continue;
        int tier = UrlPriorityTier(u);
        if (tier == 0) tier0.push_back(u);
        else if (tier == 1) tier1.push_back(u);
        else tier2.push_back(u);
    }
    std::vector<std::string> out;
    out.reserve(tier0.size() + tier1.size() + tier2.size());
    out.insert(out.end(), tier0.begin(), tier0.end());
    out.insert(out.end(), tier1.begin(), tier1.end());
    out.insert(out.end(), tier2.begin(), tier2.end());
    return out;
}

AriaSession::AriaSession(HANDLE process, HANDLE job, int port, std::string secret, std::filesystem::path configPath, bool ipv6Disabled)
    : process_(process), job_(job), port_(port), secret_(std::move(secret)), configPath_(std::move(configPath)), ipv6Disabled_(ipv6Disabled) {}

AriaSession::~AriaSession() {
    if (process_) {
        if (!ProcessExited(process_)) TerminateProcess(process_, 1);
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    std::error_code ec;
    if (!configPath_.empty()) std::filesystem::remove(configPath_, ec);
}

std::string AriaSession::CallJsonRpc(const std::string& method, const std::string& paramsJsonArray, const std::atomic<bool>* cancel, int maxRetries) {
    auto arr = nlohmann::json::parse(paramsJsonArray);
    nlohmann::json params = nlohmann::json::array();
    params.push_back("token:" + secret_);
    for (auto& el : arr) params.push_back(std::move(el));

    nlohmann::json body = {
        {"jsonrpc", "2.0"},
        {"id", "1"},
        {"method", method},
        {"params", params},
    };
    HttpRequest req;
    req.method = "POST";
    req.url = "http://127.0.0.1:" + std::to_string(port_) + "/jsonrpc";
    req.contentType = "application/json";
    req.body = body.dump();
    req.bypassProxy = true;
    req.connectTimeoutMs = 5000;
    req.receiveTimeoutMs = 5000;
    req.autoDecompress = false;

    int attempts = std::max(1, maxRetries);
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        try {
            auto resp = HttpClient::Send(req, cancel);
            if (resp.statusCode < 200 || resp.statusCode >= 300) {
                throw std::runtime_error("aria2 RPC HTTP " + std::to_string(resp.statusCode));
            }
            auto j = nlohmann::json::parse(resp.body);
            if (j.contains("error") && j["error"].is_object()) {
                std::string msg = j["error"].contains("message") && j["error"]["message"].is_string()
                    ? j["error"]["message"].get<std::string>() : "RPC error";
                throw std::runtime_error("aria2：" + msg);
            }
            return j.at("result").dump();
        } catch (const std::exception& ex) {
            if (cancel && cancel->load()) throw;
            // Don't retry explicit JSON-RPC application errors (e.g. GID not found / bad option)
            std::string msg = ex.what();
            if (StartsWith(msg, "aria2：")) throw;
            if (ProcessExited(process_) || attempt + 1 >= attempts) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
    }
    throw std::runtime_error("aria2 RPC 请求失败。");
}

std::unique_ptr<AriaSession> AriaSession::Start(int cacheMiB, const std::atomic<bool>* cancel, std::optional<bool> forceDisableIpv6) {
    auto exe = ExecutableDir() / L"vendor" / L"aria2" / L"aria2c.exe";
    if (!std::filesystem::exists(exe)) throw std::runtime_error("未找到 aria2c.exe。");
    if (cacheMiB < 0 || cacheMiB > 512) throw std::out_of_range("cacheMiB");

    bool disableIpv6 = forceDisableIpv6.value_or(g_sessionForceIpv4.load() || !HasGlobalIpv6Route());

    std::string lastError = "aria2 启动失败。";
    for (int launchTry = 0; launchTry < 3; ++launchTry) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");

        int port = PickFreeLoopbackPort();
        std::string secret = NewUuidHex() + NewUuidHex().substr(0, 16);
        auto config = std::filesystem::temp_directory_path() / (L"bili-aria-" + ToWide(NewUuidHex()) + L".conf");

        std::string confText =
            "enable-rpc=true\n"
            "rpc-listen-all=false\n"
            "rpc-listen-port=" + std::to_string(port) + "\n"
            "rpc-secret=" + secret + "\n"
            "disk-cache=" + std::to_string(cacheMiB) + "M\n"
            "file-allocation=none\n"
            "async-dns=false\n"
            "reuse-uri=true\n"
            "enable-http-keep-alive=true\n"
            "quiet=true\n"
            "console-log-level=error\n"
            "enable-color=false\n";
        if (disableIpv6) confText += "disable-ipv6=true\n";
        WriteAllTextAtomic(config, confText);

        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
        }

        std::wstring cmd = L"\"" + exe.wstring() + L"\" --conf-path=\"" + config.wstring() + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            if (job) CloseHandle(job);
            std::error_code ec;
            std::filesystem::remove(config, ec);
            throw std::runtime_error("无法启动 aria2");
        }
        if (job) AssignProcessToJobObject(job, pi.hProcess);
        CloseHandle(pi.hThread);

        std::unique_ptr<AriaSession> session(new AriaSession(pi.hProcess, job, port, secret, config, disableIpv6));
        bool exitedEarly = false;
        for (int attempt = 0; attempt < 50; ++attempt) {
            if (cancel && cancel->load()) throw std::runtime_error("已取消");
            if (ProcessExited(session->process_)) {
                exitedEarly = true;
                lastError = "aria2 启动失败。";
                break;
            }
            try {
                session->CallJsonRpc("aria2.getVersion", "[]", cancel, 1);
                std::error_code ec;
                std::filesystem::remove(config, ec);
                return session;
            } catch (...) {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            }
        }
        if (!exitedEarly) lastError = "aria2 启动超时。";
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    throw std::runtime_error(lastError);
}

void AriaSession::DownloadAttempt(
    const std::vector<std::string>& urls,
    const std::filesystem::path& directory,
    const std::string& name,
    const std::function<void(const std::string&)>& progress,
    const std::string& label,
    const std::string& userAgent,
    int connections,
    TransferControl* control,
    bool sendRangeZeroHeader) {
    if (control) control->WaitIfPaused();
    const std::atomic<bool>* cancel = control ? &control->CancelFlag() : nullptr;

    int effectiveConns = sendRangeZeroHeader ? 1 : connections;
    nlohmann::json headers = nlohmann::json::array({"Origin: https://www.bilibili.com"});
    if (sendRangeZeroHeader) {
        headers.push_back("Range: bytes=0-");
    }

    nlohmann::json opts = {
        {"dir", PathToUtf8(directory)},
        {"out", name},
        {"split", std::to_string(effectiveConns)},
        {"max-connection-per-server", std::to_string(std::min(effectiveConns, 16))},
        {"min-split-size", "1M"},
        {"referer", "https://www.bilibili.com/"},
        {"user-agent", userAgent},
        {"header", headers},
        {"max-tries", "5"},
        {"retry-wait", "2"},
        {"connect-timeout", "15"},
        {"timeout", "30"},
        {"auto-file-renaming", "false"},
        {"allow-overwrite", "true"},
    };
    nlohmann::json params = nlohmann::json::array({urls, opts});
    std::string gid = nlohmann::json::parse(CallJsonRpc("aria2.addUri", params.dump(), cancel)).get<std::string>();

    auto forceRemove = [&] {
        try { CallJsonRpc("aria2.forceRemove", nlohmann::json::array({gid}).dump(), nullptr, 1); } catch (...) {}
        try { CallJsonRpc("aria2.removeDownloadResult", nlohmann::json::array({gid}).dump(), nullptr, 1); } catch (...) {}
    };

    auto lastProgress = std::chrono::steady_clock::now();
    int64_t lastBytes = -1;

    try {
        for (;;) {
            if (ProcessExited(process_)) throw std::runtime_error("aria2 意外退出。");
            auto status = nlohmann::json::parse(CallJsonRpc("aria2.tellStatus", nlohmann::json::array({gid}).dump(), cancel));
            std::string state = status.at("status").get<std::string>();
            if (state == "complete") {
                try { CallJsonRpc("aria2.removeDownloadResult", nlohmann::json::array({gid}).dump(), nullptr, 1); } catch (...) {}
                return;
            }
            if (state == "error" || state == "removed") {
                std::string msg = status.contains("errorMessage") && status["errorMessage"].is_string()
                    ? status["errorMessage"].get<std::string>() : "下载失败";
                if (msg.empty()) msg = "下载失败";
                throw std::runtime_error(msg);
            }
            if (control && control->IsPaused()) {
                if (state != "paused") {
                    try {
                        CallJsonRpc("aria2.pause", nlohmann::json::array({gid}).dump(), cancel);
                    } catch (...) {
                        auto latest = nlohmann::json::parse(CallJsonRpc("aria2.tellStatus", nlohmann::json::array({gid}).dump(), cancel));
                        if (latest.at("status").get<std::string>() == "complete") return;
                        throw;
                    }
                }
                control->WaitIfPaused();
                CallJsonRpc("aria2.unpause", nlohmann::json::array({gid}).dump(), cancel);
                lastProgress = std::chrono::steady_clock::now();
                continue;
            }
            if (cancel && cancel->load()) throw std::runtime_error("已取消");

            int64_t completed = std::stoll(status.at("completedLength").get<std::string>());
            int64_t total = std::stoll(status.at("totalLength").get<std::string>());
            int64_t speed = status.contains("downloadSpeed") ? std::stoll(status["downloadSpeed"].get<std::string>()) : 0;
            int activeConns = status.contains("connections") ? std::stoi(status["connections"].get<std::string>()) : 0;

            if (completed > lastBytes) {
                lastBytes = completed;
                lastProgress = std::chrono::steady_clock::now();
            } else if (std::chrono::steady_clock::now() - lastProgress > std::chrono::minutes(2)) {
                throw std::runtime_error("下载长时间没有进度，请检查网络后重试。");
            }

            if (control && control->onProgress) {
                control->onProgress(TransferProgress{label, completed, total, speed, activeConns});
            }
            if (progress) {
                progress("下载" + label + "：" + std::to_string(completed / 1048576) + " / " + std::to_string(total / 1048576) + " MiB");
            }

            for (int i = 0; i < 14; ++i) {
                if (cancel && cancel->load()) throw std::runtime_error("已取消");
                if (control && control->IsPaused()) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
    } catch (...) {
        forceRemove();
        throw;
    }
}

void AriaSession::Download(
    const std::vector<std::string>& urls,
    const std::filesystem::path& directory,
    const std::string& name,
    const std::function<void(const std::string&)>& progress,
    const std::string& label,
    const std::string& userAgent,
    int connections,
    TransferControl* control) {
    if (connections < 1 || connections > 64) throw std::out_of_range("connections");
    auto ordered = OrderMediaUrls(urls);
    if (ordered.empty()) throw std::invalid_argument("媒体地址列表为空。");

    const std::atomic<bool>* cancel = control ? &control->CancelFlag() : nullptr;

    // Partition into official/non-PCDN URLs first; PCDN mirrors are used only as fallback.
    std::vector<std::string> nonPcdn;
    std::vector<std::string> pcdn;
    for (const auto& u : ordered) {
        if (IsPcdnUrl(u)) pcdn.push_back(u);
        else nonPcdn.push_back(u);
    }

    struct Plan {
        std::vector<std::string> uris;
        int conns;
    };
    std::vector<Plan> plans;
    int reducedConns = std::min(connections, 4);

    if (!nonPcdn.empty()) {
        // First try primary official CDN (or combined official CDNs)
        plans.push_back({{nonPcdn[0]}, connections});
        for (size_t i = 1; i < nonPcdn.size(); ++i) {
            plans.push_back({{nonPcdn[i]}, reducedConns});
        }
        // Retry primary official CDN with fewer connections if high concurrency was throttled
        if (connections > reducedConns) {
            plans.push_back({{nonPcdn[0]}, std::min(connections, 2)});
        }
    }
    for (const auto& u : pcdn) {
        plans.push_back({{u}, reducedConns});
    }

    std::string lastError = "下载失败";
    for (size_t i = 0; i < plans.size(); ++i) {
        if (cancel && cancel->load()) throw std::runtime_error("已取消");
        if (i > 0) {
            CleanupPartialFiles(directory, name);
            if (ProcessExited(process_)) throw std::runtime_error("aria2 意外退出。");
            for (int w = 0; w < 10; ++w) {
                if (cancel && cancel->load()) throw std::runtime_error("已取消");
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        try {
            DownloadAttempt(plans[i].uris, directory, name, progress, label, userAgent, plans[i].conns, control, false);
            return;
        } catch (const std::exception& ex) {
            if (cancel && cancel->load()) throw;
            lastError = ex.what();
            if (ProcessExited(process_)) throw;
            if (lastError.find("status=567") != std::string::npos) {
                CleanupPartialFiles(directory, name);
                try {
                    DownloadAttempt(plans[i].uris, directory, name, progress, label, userAgent, 1, control, true);
                    return;
                } catch (const std::exception& ex2) {
                    if (cancel && cancel->load()) throw;
                    lastError = ex2.what();
                    if (ProcessExited(process_)) throw;
                }
            }
        }
    }
    throw std::runtime_error(lastError);
}

} // namespace bili
