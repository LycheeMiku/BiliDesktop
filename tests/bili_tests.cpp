#include "core/app_settings.hpp"
#include "core/aria2_session.hpp"
#include "core/audio_metadata.hpp"
#include "core/backup_store.hpp"
#include "core/bili_api.hpp"
#include "core/credential_store.hpp"
#include "core/download_naming.hpp"
#include "core/download_queue.hpp"
#include "core/live_engine.hpp"
#include "core/live_flv.hpp"
#include "core/live_merge.hpp"
#include "core/localizer.hpp"
#include "core/media_download.hpp"
#include "core/ranged_download.hpp"
#include "core/single_instance.hpp"
#include "core/startup_registration.hpp"
#include "core/update_checker.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <shlwapi.h>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

int g_passed = 0;
int g_failed = 0;

void Expect(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++g_failed;
    } else {
        ++g_passed;
    }
}

struct MemoryStartupStore : bili::IStartupValueStore {
    std::optional<std::string> value;
    bool isStr = true;
    std::optional<std::string> Read(bool& isString) override {
        isString = isStr;
        return value;
    }
    void Write(const std::string& command) override { value = command; isStr = true; }
    void Delete() override { value.reset(); }
};

void TestComCtl32V6Loaded() {
    bili::ui::InitCommonControlsV6();
    HMODULE hMod = GetModuleHandleW(L"comctl32.dll");
    Expect(hMod != nullptr, "comctl32.dll is loaded");
    if (hMod) {
        auto fn = reinterpret_cast<DLLGETVERSIONPROC>(GetProcAddress(hMod, "DllGetVersion"));
        Expect(fn != nullptr, "comctl32.dll exports DllGetVersion");
        if (fn) {
            DLLVERSIONINFO dvi{};
            dvi.cbSize = sizeof(dvi);
            HRESULT hr = fn(&dvi);
            Expect(SUCCEEDED(hr), "DllGetVersion succeeded");
            Expect(dvi.dwMajorVersion >= 6, "comctl32.dll major version is >= 6");
            std::cout << "  comctl32.dll version: " << dvi.dwMajorVersion << "." << dvi.dwMinorVersion << "." << dvi.dwBuildNumber << "\n";
        }
    }
}

void TestBiliParsersAndWbi() {
    Expect(bili::BiliApi::ExtractBvid("https://www.bilibili.com/video/BV1xx411c7mD?p=2") == "BV1xx411c7mD", "ExtractBvid URL");
    Expect(bili::BiliApi::ExtractBvid("bv1xx411c7mD") == "BV1xx411c7mD", "ExtractBvid lowercase");

    int64_t aid = 0;
    Expect(bili::BiliApi::TryParseAvid("av170001", aid) && aid == 170001, "TryParseAvid bare");
    Expect(bili::BiliApi::TryParseAvid("https://www.bilibili.com/video/av170001", aid) && aid == 170001, "TryParseAvid url");
    Expect(bili::BiliApi::RequestedPage("https://www.bilibili.com/video/BV1xx411c7mD?p=3", 5) == 2, "RequestedPage");

    std::string kind; int64_t id = 0;
    Expect(bili::BiliApi::TryParsePgc("https://www.bilibili.com/bangumi/play/ep12345", kind, id) && kind == "ep" && id == 12345, "TryParsePgc");
    Expect(bili::BiliApi::TryParseCourse("https://www.bilibili.com/cheese/play/ss789", kind, id) && kind == "ss" && id == 789, "TryParseCourse");

    int64_t mid = 0, sid = 0;
    Expect(bili::BiliApi::TryParseCollectionLink("https://space.bilibili.com/12345/channel/collectiondetail?sid=99", mid, sid) && mid == 12345 && sid == 99, "TryParseCollectionLink");
    Expect(bili::BiliApi::TryParseUploader("https://space.bilibili.com/54321/video", mid) && mid == 54321, "TryParseUploader");

    std::string signedQ = bili::BiliApi::SignWbi({{"foo", "114"}, {"bar", "514"}, {"baz", "1919810"}}, "ea1db124af3c7062474693fa704f4ff8", 1702204169);
    Expect(signedQ.find("&w_rid=") != std::string::npos && signedQ.find("wts=1702204169") != std::string::npos, "SignWbi produces query + w_rid");
}

void TestNamingAndMetadata() {
    Expect(bili::DownloadNaming::SafeComponent("CON") == "_CON", "SafeComponent reserved CON");
    Expect(bili::DownloadNaming::SafeComponent("a:b/c?d*") == "a_b_c_d_", "SafeComponent invalid chars");
    Expect(bili::BatchPolicy::FileName("BV1xx411c7mD", 2, "Part 2", false, true) == "BV1xx411c7mD_P002_Part 2.mkv", "BatchPolicy FileName mkv");
    Expect(bili::BatchPolicy::FileName("BV1xx411c7mD", 1, "Audio", true, false) == "BV1xx411c7mD_P001_Audio.m4a", "BatchPolicy FileName m4a");

    bili::AudioStream flac{30251, "fLaC", 1000000, "https://example.com/a", {}, {}};
    Expect(bili::BatchPolicy::NeedsMatroska(flac), "FLAC needs Matroska");
}

void TestSettingsAndCredentials(const std::filesystem::path& tmpDir) {
    auto settingsPath = tmpDir / L"settings.json";
    bili::AppSettings::SetFileOverride(settingsPath);
    bili::AppSettingsData d;
    d.userAgent = "TestAgent/1.0";
    d.transfer = {16, 64, 6};
    d.language = "en";
    d.downloadDirectory = bili::PathToUtf8(tmpDir);
    d.allowBackground = true;
    d.useDefaultVideoDirectory = false;
    bili::AppSettings::SaveAll(d);
    auto loaded = bili::AppSettings::LoadAll();
    Expect(loaded.userAgent == "TestAgent/1.0" && loaded.transfer.connections == 16 && loaded.transfer.cacheMiB == 64 && loaded.transfer.maxConcurrentTasks == 6 && loaded.language == "en" && loaded.allowBackground && !loaded.useDefaultVideoDirectory, "AppSettings round-trip");
    bili::AppSettings::SetFileOverride(std::nullopt);

    auto credPath = tmpDir / L"account.dat";
    bili::SavedBiliAccounts accs;
    accs.activeMid = 42;
    accs.accounts.push_back({42, "Tester", {"SESSDATA=abc123; bili_jct=xyz", 1800000000}});
    bili::CredentialStore::SaveAccounts(accs, credPath);
    auto [loadedAccs, legacy] = bili::CredentialStore::LoadAccounts(credPath);
    Expect(!legacy.has_value() && loadedAccs.activeMid == 42 && loadedAccs.accounts.size() == 1 && loadedAccs.accounts[0].name == "Tester" && loadedAccs.accounts[0].credential.cookie == "SESSDATA=abc123; bili_jct=xyz", "CredentialStore DPAPI V2 round-trip");
}

void TestBackupStoreSqlite(const std::filesystem::path& tmpDir) {
    auto dbPath = tmpDir / L"backups.db";
    bili::BackupStore store(dbPath);
    bili::FavoriteFolder f1{1001, "MyFav", 10};
    store.Add(42, f1, bili::PathToUtf8(tmpDir), 15);
    auto rules = store.List();
    Expect(rules.size() == 1 && rules[0].folderId == 1001 && rules[0].intervalMinutes == 15, "BackupStore add/list");

    store.AddKeyword({"miku", "vocaloid"}, 1700000000, bili::PathToUtf8(tmpDir), 120, bili::KeywordMatchMode::All, 1500);
    auto kwRules = store.ListKeywords();
    Expect(kwRules.size() == 1 && kwRules[0].terms.size() == 2 && kwRules[0].matchMode == bili::KeywordMatchMode::All && kwRules[0].queryDelayMs == 1500, "BackupStore keyword add/list");
    Expect(!store.KeywordHasAnyCompleted(kwRules[0].id, "BV1xx411c7mD"), "KeywordHasAnyCompleted false before completion");
    auto dummyOut = tmpDir / L"dummy.mp4";
    bili::WriteAllTextAtomic(dummyOut, "ok");
    store.MarkKeywordCompleted(kwRules[0].id, "BV1xx411c7mD", 12345, bili::PathToUtf8(dummyOut));
    Expect(store.KeywordHasAnyCompleted(kwRules[0].id, "BV1xx411c7mD"), "KeywordHasAnyCompleted true after completion");
}

void TestDownloadQueueAndCdnOrdering(const std::filesystem::path& tmpDir) {
    // 1. Verify official CDN URLs are prioritized over Akamai and PCDN mirrors
    std::vector<std::string> rawUrls = {
        "https://xy123x45x67x89xy.mcdn.bilivideo.cn:4483/v1/resource/test.m4s",
        "https://upos-hz-mirrorakam.akamaized.net/upgcxcode/test.m4s",
        "https://upos-sz-mirrorcos.bilivideo.com/upgcxcode/test.m4s",
        "https://foo.szbdyd.com/test.m4s",
        "https://upos-sz-mirrorali.bilivideo.com/upgcxcode/test.m4s",
    };
    auto ordered = bili::AriaSession::OrderMediaUrls(rawUrls);
    Expect(ordered.size() == 5, "OrderMediaUrls preserves all unique URLs");
    Expect(ordered[0].find("upos-sz-mirrorcos.bilivideo.com") != std::string::npos, "OrderMediaUrls puts primary bilivideo.com first");
    Expect(ordered[1].find("upos-sz-mirrorali.bilivideo.com") != std::string::npos, "OrderMediaUrls puts backup bilivideo.com second");
    Expect(ordered[2].find("upos-hz-mirrorakam.akamaized.net") != std::string::npos, "OrderMediaUrls puts akamaized.net after bilivideo.com");
    Expect(bili::AriaSession::IsPcdnUrl(ordered[3]) && bili::AriaSession::IsPcdnUrl(ordered[4]), "OrderMediaUrls moves PCDN mirrors to the end");

    // 2. Verify MediaDownload::IsRetryableTransferError & IPv6 unreachable detection
    Expect(bili::MediaDownload::IsRetryableTransferError("The response status is not successful. status=403"), "HTTP 403 is retryable");
    Expect(bili::MediaDownload::IsRetryableTransferError("请求被平台拦截（HTTP 412）"), "HTTP 412 is retryable");
    Expect(!bili::MediaDownload::IsRetryableTransferError("当前账号只能获取预览，未作为完整视频下载。"), "Preview restriction is not retryable");
    Expect(!bili::MediaDownload::IsRetryableTransferError("已取消"), "Cancel is not retryable");
    Expect(bili::AriaSession::IsIpv6UnreachableError("Network problem has occurred. cause:A socket operation was attempted to an unreachable network."), "Detects Windows WSAENETUNREACH");
    Expect(bili::AriaSession::IsIpv6UnreachableError("Network is unreachable"), "Detects POSIX network unreachable");
    Expect(!bili::AriaSession::IsIpv6UnreachableError("The response status is not successful. status=403"), "403 is not IPv6 unreachable");
    (void)bili::AriaSession::HasGlobalIpv6Route();
    Expect(std::string(bili::kAppVersion) == "v1.0.2", "Application version is v1.0.2");

    // 3. Stress-test DownloadQueue with 120 queued items under maxConcurrentTasks = 4
    auto prevOpts = bili::MediaDownload::CurrentOptions();
    bili::MediaDownload::Configure({8, 16, 4});
    {
        auto histPath = tmpDir / L"stress-history.json";
        bili::DownloadQueue q(histPath);
        std::atomic<int> running{0};
        std::atomic<int> maxObserved{0};
        std::atomic<int> finished{0};
        std::vector<std::shared_ptr<bili::DownloadEntry>> entries;
        constexpr int kCount = 120;
        entries.reserve(kCount);
        for (int i = 0; i < kCount; ++i) {
            auto outPath = bili::PathToUtf8(tmpDir / (L"item_" + std::to_wstring(i) + L".mp4"));
            entries.push_back(q.Enqueue("Task " + std::to_string(i), outPath,
                [outPath, &running, &maxObserved, &finished](bili::TransferControl& ctrl, const std::function<void(const std::string&)>&) -> std::string {
                    int cur = ++running;
                    int prev = maxObserved.load();
                    while (cur > prev && !maxObserved.compare_exchange_weak(prev, cur)) {}
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                    --running;
                    if (ctrl.IsCanceled()) throw std::runtime_error("已取消");
                    ++finished;
                    return outPath;
                }));
        }
        // Cancel the last 10 waiting entries while tasks are running to verify fast cancel & no hang
        std::vector<int64_t> cancelIds;
        for (int i = kCount - 10; i < kCount; ++i) cancelIds.push_back(entries[i]->Id());
        q.CancelMany(cancelIds);
        for (auto& e : entries) e->WaitCompletion();

        int doneCount = 0, cancelCount = 0, failCount = 0;
        for (auto& e : entries) {
            auto st = e->State();
            if (st == bili::DownloadState::Completed) ++doneCount;
            else if (st == bili::DownloadState::Canceled) ++cancelCount;
            else if (st == bili::DownloadState::Failed) ++failCount;
        }
        Expect(failCount == 0, "DownloadQueue 120-item stress test has zero failures");
        Expect(doneCount + cancelCount == kCount, "DownloadQueue 120-item stress test completes or cancels every item");
        Expect(maxObserved.load() <= 4, "DownloadQueue respects maxConcurrentTasks concurrency bound");
        Expect(q.WorkerCountForTest() <= 4, "DownloadQueue uses bounded worker threads (no thread explosion)");
    }

    // 4. Batch select-all cancel & clear 1,000 items latency and correctness test
    {
        auto histPath = tmpDir / L"bulk-clear-history.json";
        bili::DownloadQueue q(histPath);
        std::atomic<bool> gate{false};
        std::vector<int64_t> allIds;
        constexpr int kBulk = 1000;
        allIds.reserve(kBulk);
        for (int i = 0; i < kBulk; ++i) {
            auto outPath = bili::PathToUtf8(tmpDir / (L"bulk_" + std::to_wstring(i) + L".mp4"));
            auto e = q.Enqueue("Bulk " + std::to_string(i), outPath,
                [outPath, &gate](bili::TransferControl& ctrl, const std::function<void(const std::string&)>&) -> std::string {
                    while (!gate.load() && !ctrl.IsCanceled()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                    if (ctrl.IsCanceled()) throw std::runtime_error("已取消");
                    return outPath;
                });
            allIds.push_back(e->Id());
        }
        // Try RemoveMany while tasks are still active: active items must be skipped safely
        auto activeRes = q.RemoveMany(allIds);
        Expect(activeRes.removed == 0 && activeRes.skippedActive == kBulk, "RemoveMany skips active entries without blocking");

        auto t0 = std::chrono::steady_clock::now();
        q.CancelMany(allIds);
        gate.store(true);
        q.CancelAllAndWait();
        auto rmRes = q.RemoveMany(allIds);
        auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        Expect(rmRes.removed == kBulk && rmRes.skippedActive == 0, "RemoveMany removes all 1000 canceled items in one batch");
        Expect(q.Snapshots().empty(), "DownloadQueue is empty after RemoveMany");
        Expect(elapsedMs < 1500, "Bulk cancel + clear of 1000 items completes rapidly without freeze");
        std::cout << "  Bulk cancel+remove 1000 items took: " << elapsedMs << " ms\n";
    }
    bili::MediaDownload::Configure(prevOpts);
}

void TestStartupAndSingleInstance() {
    MemoryStartupStore st;
    auto exe = std::filesystem::path(L"C:\\Tools\\BiliDesktop.exe");
    Expect(bili::StartupRegistration::GetState(st, exe) == bili::StartupState::Disabled, "Startup disabled initially");
    bili::StartupRegistration::SetEnabled(st, exe, true);
    Expect(bili::StartupRegistration::GetState(st, exe) == bili::StartupState::Enabled, "Startup enabled");
    bili::StartupRegistration::SetEnabled(st, exe, false);
    Expect(bili::StartupRegistration::GetState(st, exe) == bili::StartupState::Disabled, "Startup disabled after removal");

    std::string uniq = "bili-test-" + bili::NewUuidHex();
    bili::SingleInstance primary(uniq);
    Expect(primary.IsPrimary(), "SingleInstance primary acquired");
    std::atomic<bool> activated{false};
    primary.StartListening([&] { activated.store(true); });
    bool secIsPrimary = true;
    bool notifyOk = false;
    std::thread secThread([&] {
        bili::SingleInstance secondary(uniq);
        secIsPrimary = secondary.IsPrimary();
        notifyOk = secondary.NotifyPrimary(2000);
    });
    secThread.join();
    Expect(!secIsPrimary, "SingleInstance secondary detected");
    Expect(notifyOk, "SingleInstance pipe notify succeeded");
    Expect(activated.load(), "SingleInstance activation callback fired");
    primary.Stop();
}

void TestLocalizerAndUpdateChecker() {
    bili::Localizer::Apply("en");
    Expect(bili::Localizer::Translate("设置") == "Settings", "Localizer en translation");
    Expect(bili::Localizer::Dynamic("解析失败：test") == "Parse failed: test", "Localizer en dynamic prefix");
    bili::Localizer::Apply("zh-TW");
    Expect(bili::Localizer::Translate("设置") == "設定", "Localizer zh-TW translation");
    bili::Localizer::Apply("zh-CN");

    Expect(bili::UpdateChecker::IsMainlandTimeZone("China Standard Time"), "Mainland TZ check");
    Expect(bili::UpdateChecker::Sources("China Standard Time").size() > 1, "Mainland mirror sources");
    std::string sampleJson = R"([
        {"draft":false,"tag_name":"v1.0.0","published_at":"2026-11-01T00:00:00Z","body":"cur"},
        {"draft":false,"tag_name":"v1.2.0-beta.1","published_at":"2026-12-01T00:00:00Z","body":"beta"},
        {"draft":false,"tag_name":"v1.2.0","published_at":"2026-12-10T00:00:00Z","body":"stable"}
    ])";
    auto rel = bili::UpdateChecker::ParseReleases(sampleJson, "v1.0.0");
    Expect(rel.has_value() && rel->version == "v1.2.0", "UpdateChecker picks highest release");
}

void TestLiveFlvAndGrouping(const std::filesystem::path& tmpDir) {
    Expect(bili::LiveEngine::ParseRoomId("https://live.bilibili.com/21452505?from=search") == 21452505, "ParseRoomId URL");
    Expect(bili::LiveEngine::ParseRoomId("21452505") == 21452505, "ParseRoomId numeric");

    std::vector<bili::LiveStreamChoice> choices = {
        {"hevc", 10000, {"https://cdn/hevc10000.flv"}},
        {"avc", 10000, {"https://cdn/avc10000.flv"}},
    };
    auto urls = bili::LiveEngine::SelectStreamUrls(choices, "avc10000,hevc10000");
    Expect(urls.size() == 2 && urls[0] == "https://cdn/avc10000.flv", "LiveEngine priority selection");

    // Synthetic minimal FLV stream test
    int segmentsOpened = 0;
    uint64_t closedBytes = 0;
    bili::FlvStreamWriter writer(
        [&] { ++segmentsOpened; return tmpDir / (L"seg_" + std::to_wstring(segmentsOpened) + L".flv"); },
        [&](const std::filesystem::path&, uint64_t bytes) { closedBytes += bytes; },
        0, 100);
    // FLV header (9 bytes) + PrevTagSize0 (4 bytes) + 1 video keyframe tag (11 + 4 + 4 bytes)
    uint8_t flvBytes[] = {
        'F','L','V', 0x01, 0x05, 0,0,0,9, 0,0,0,0,
        9, 0,0,4, 0,0,10, 0, 0,0,0, 0x17,0x01,0x00,0x00, 0,0,0,15
    };
    Expect(writer.Feed(flvBytes, sizeof(flvBytes)) && writer.HasValidHeader(), "FlvStreamWriter parses valid FLV");
    writer.Close();
    Expect(segmentsOpened == 1 && closedBytes > 20, "FlvStreamWriter wrote segment");

    // Session grouping test
    std::vector<bili::LiveEvent> evs = {
        {"started", "s1", 100, 1000, std::nullopt},
        {"file", "s1", 100, 1050, "a.flv"},
        {"ended", "s1", 100, 1060, std::nullopt},
        {"started", "s2", 100, 1100, std::nullopt},
        {"file", "s2", 100, 1150, "b.flv"},
        {"ended", "s2", 100, 1160, std::nullopt},
    };
    auto files = bili::LiveSessionGrouping::RelatedFiles(evs, 100, "s2", 120);
    Expect(files.size() == 2 && files[0] == "a.flv" && files[1] == "b.flv", "LiveSessionGrouping clusters adjacent sessions");
}

void TestRangedDownloaderAgainst567And403(const std::filesystem::path& tmpDir) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    constexpr size_t kPayloadSize = 5 * 1024 * 1024; // 5 MiB (> 2 chunks of 2 MiB)
    std::vector<uint8_t> payload(kPayloadSize);
    for (size_t i = 0; i < kPayloadSize; ++i) {
        payload[i] = static_cast<uint8_t>((i * 131 + 17) & 0xFF);
    }
    std::string expectedHash = bili::Sha256HexLower(payload.data(), payload.size());

    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Expect(listenSock != INVALID_SOCKET, "Mock server socket created");
    if (listenSock == INVALID_SOCKET) return;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(listenSock, 32) != 0) {
        closesocket(listenSock);
        Expect(false, "Mock server bind/listen failed");
        return;
    }
    int addrLen = sizeof(addr);
    getsockname(listenSock, reinterpret_cast<sockaddr*>(&addr), &addrLen);
    int port = ntohs(addr.sin_port);

    std::atomic<bool> stopServer{false};
    std::atomic<int> strict206Hits{0};
    std::atomic<int> fail567Hits{0};
    std::atomic<int> rejectedNonRange{0};
    std::atomic<int> rejectedOpenRange{0};
    std::mutex handlerMu;
    std::vector<std::thread> handlers;

    auto sendAll = [](SOCKET s, const char* data, size_t len) {
        size_t sent = 0;
        while (sent < len) {
            int chunk = static_cast<int>(std::min<size_t>(len - sent, 65536));
            int n = send(s, data + sent, chunk, 0);
            if (n <= 0) break;
            sent += static_cast<size_t>(n);
        }
    };

    std::thread serverThread([&] {
        while (!stopServer.load()) {
            SOCKET client = accept(listenSock, nullptr, nullptr);
            if (client == INVALID_SOCKET) break;
            std::lock_guard lock(handlerMu);
            handlers.emplace_back([&, client] {
                std::string reqBuf;
                char tmp[2048];
                while (reqBuf.find("\r\n\r\n") == std::string::npos && reqBuf.size() < 16384) {
                    int n = recv(client, tmp, sizeof(tmp), 0);
                    if (n <= 0) break;
                    reqBuf.append(tmp, static_cast<size_t>(n));
                }
                auto lineEnd = reqBuf.find("\r\n");
                std::string requestLine = lineEnd != std::string::npos ? reqBuf.substr(0, lineEnd) : reqBuf;
                std::string reqLow = bili::ToLowerAscii(reqBuf);

                auto replySimple = [&](const char* statusLine) {
                    std::string r = std::string("HTTP/1.1 ") + statusLine + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    sendAll(client, r.data(), r.size());
                };

                if (requestLine.find(" /fail567 ") != std::string::npos) {
                    ++fail567Hits;
                    replySimple("567 Blocked");
                } else if (requestLine.find(" /norange ") != std::string::npos) {
                    std::string hdr = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\ntest";
                    sendAll(client, hdr.data(), hdr.size());
                } else if (requestLine.find(" /strict206 ") != std::string::npos) {
                    size_t rPos = reqLow.find("\r\nrange:");
                    if (rPos == std::string::npos) {
                        ++rejectedNonRange;
                        replySimple("567 Blocked");
                    } else {
                        size_t valStart = rPos + 8;
                        size_t valEnd = reqLow.find("\r\n", valStart);
                        std::string val = bili::Trim(reqLow.substr(valStart, valEnd == std::string::npos ? std::string::npos : valEnd - valStart));
                        long long s = -1, e = -1;
                        if (bili::StartsWith(val, "bytes=") && std::sscanf(val.c_str() + 6, "%lld-%lld", &s, &e) == 2 && s >= 0 && e >= s) {
                            size_t start = static_cast<size_t>(s);
                            size_t end = std::min<size_t>(static_cast<size_t>(e), kPayloadSize - 1);
                            size_t bodyLen = end - start + 1;
                            ++strict206Hits;
                            std::string hdr = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " +
                                std::to_string(start) + "-" + std::to_string(end) + "/" + std::to_string(kPayloadSize) +
                                "\r\nContent-Length: " + std::to_string(bodyLen) +
                                "\r\nConnection: close\r\n\r\n";
                            sendAll(client, hdr.data(), hdr.size());
                            sendAll(client, reinterpret_cast<const char*>(payload.data() + start), bodyLen);
                        } else {
                            // Open-ended "bytes=0-" -> rejected with 403 like Akamai!
                            ++rejectedOpenRange;
                            replySimple("403 Forbidden");
                        }
                    }
                } else {
                    replySimple("404 Not Found");
                }
                closesocket(client);
            });
        }
    });

    std::string base = "http://127.0.0.1:" + std::to_string(port);
    auto outPath = tmpDir / L"ranged_strict206.bin";
    bili::TransferControl ctrl;
    auto res = bili::RangedDownloader::Download(
        {base + "/fail567", base + "/strict206"},
        outPath,
        nullptr,
        "视频",
        "TestAgent/1.0",
        4,
        &ctrl);

    Expect(res == bili::RangedDownloadResult::Completed, "RangedDownloader completes via closed-range failover");
    Expect(fail567Hits.load() >= 1, "RangedDownloader hit /fail567 and failed over");
    Expect(strict206Hits.load() >= 4, "RangedDownloader fetched probe + multiple closed-range chunks");
    Expect(rejectedNonRange.load() == 0 && rejectedOpenRange.load() == 0, "RangedDownloader sent only closed Range requests");
    Expect(std::filesystem::exists(outPath) && std::filesystem::file_size(outPath) == kPayloadSize, "RangedDownloader output size matches 5 MiB");
    Expect(bili::Sha256FileHexLower(outPath) == expectedHash, "RangedDownloader SHA-256 matches original 5 MiB payload");

    auto noRangeOut = tmpDir / L"ranged_fallback.bin";
    auto fbRes = bili::RangedDownloader::Download({base + "/norange"}, noRangeOut, nullptr, "视频", "TestAgent/1.0", 4, nullptr);
    Expect(fbRes == bili::RangedDownloadResult::FallbackRequired, "RangedDownloader returns FallbackRequired on HTTP 200");

    stopServer.store(true);
    closesocket(listenSock);
    if (serverThread.joinable()) serverThread.join();
    std::vector<std::thread> toJoin;
    {
        std::lock_guard lock(handlerMu);
        toJoin = std::move(handlers);
    }
    for (auto& t : toJoin) {
        if (t.joinable()) t.join();
    }
}

void TestQrBitmap() {
    HBITMAP bmp = bili::ui::CreateQrBitmap("https://passport.bilibili.com/h5-app/passport/login/scan?navhide=1", 220);
    Expect(bmp != nullptr, "CreateQrBitmap generates valid HBITMAP");
    if (bmp) DeleteObject(bmp);
}

} // namespace

int main() {
    auto tmpDir = std::filesystem::temp_directory_path() / (L"bili-tests-" + bili::ToWide(bili::NewUuidHex()));
    std::filesystem::create_directories(tmpDir);
    try {
        TestComCtl32V6Loaded();
        TestBiliParsersAndWbi();
        TestNamingAndMetadata();
        TestSettingsAndCredentials(tmpDir);
        TestBackupStoreSqlite(tmpDir);
        TestDownloadQueueAndCdnOrdering(tmpDir);
        TestRangedDownloaderAgainst567And403(tmpDir);
        TestStartupAndSingleInstance();
        TestLocalizerAndUpdateChecker();
        TestLiveFlvAndGrouping(tmpDir);
        TestQrBitmap();
    } catch (const std::exception& ex) {
        std::cerr << "[EXCEPTION] " << ex.what() << "\n";
        ++g_failed;
    }
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);

    std::cout << "BiliDesktopTests finished: " << g_passed << " passed, " << g_failed << " failed.\n";
    return g_failed == 0 ? 0 : 1;
}
