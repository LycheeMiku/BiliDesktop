#include "core/live_danmaku.hpp"
#include "core/http_client.hpp"
#include "core/utf8.hpp"

#include <windows.h>
#include <winhttp.h>
#include <json.hpp>
#include <miniz.h>
#include <cstdio>
#include <vector>

namespace bili {

namespace {

uint32_t ReadBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}
uint16_t ReadBE16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}
void WriteBE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}
void WriteBE16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(v & 0xFF);
}

std::vector<uint8_t> MakePacket(uint32_t op, const std::string& body) {
    uint32_t total = static_cast<uint32_t>(16 + body.size());
    std::vector<uint8_t> pkt(total);
    WriteBE32(pkt.data(), total);
    WriteBE16(pkt.data() + 4, 16);
    WriteBE16(pkt.data() + 6, 1);
    WriteBE32(pkt.data() + 8, op);
    WriteBE32(pkt.data() + 12, 1);
    if (!body.empty()) memcpy(pkt.data() + 16, body.data(), body.size());
    return pkt;
}

std::string XmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20 || c == '\t' || c == '\n' || c == '\r') out.push_back(c);
                break;
        }
    }
    return out;
}

bool ZlibInflate(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out) {
    out.clear();
    mz_stream strm{};
    if (mz_inflateInit(&strm) != MZ_OK) return false;
    strm.next_in = src;
    strm.avail_in = static_cast<unsigned int>(srcLen);
    uint8_t tmp[16384];
    int status = MZ_OK;
    while (status == MZ_OK) {
        strm.next_out = tmp;
        strm.avail_out = sizeof(tmp);
        status = mz_inflate(&strm, MZ_NO_FLUSH);
        size_t have = sizeof(tmp) - strm.avail_out;
        if (have > 0) out.insert(out.end(), tmp, tmp + have);
        if (out.size() > 8 * 1024 * 1024) { mz_inflateEnd(&strm); return false; }
    }
    mz_inflateEnd(&strm);
    return status == MZ_STREAM_END;
}

} // namespace

LiveDanmakuClient::LiveDanmakuClient(int roomId, std::string cookie, LiveDanmakuCallbacks callbacks)
    : roomId_(roomId), cookie_(std::move(cookie)), callbacks_(std::move(callbacks)) {}

LiveDanmakuClient::~LiveDanmakuClient() {
    Stop();
    EndXmlRecording();
}

void LiveDanmakuClient::Start() {
    if (worker_.joinable()) return;
    stopping_.store(false);
    worker_ = std::thread([this] { RunLoop(); });
}

void LiveDanmakuClient::Stop() {
    stopping_.store(true);
    if (worker_.joinable()) worker_.join();
}

void LiveDanmakuClient::BeginXmlRecording(const std::filesystem::path& xmlPath, int64_t startUnixMs) {
    std::lock_guard lock(xmlMu_);
    if (xmlOut_.is_open()) {
        xmlOut_ << "</i>\n";
        xmlOut_.close();
    }
    if (!xmlPath.parent_path().empty()) std::filesystem::create_directories(xmlPath.parent_path());
    xmlOut_.open(xmlPath, std::ios::binary | std::ios::trunc);
    xmlStartMs_ = startUnixMs;
    if (xmlOut_.is_open()) {
        xmlOut_ << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<i>\n";
    }
}

void LiveDanmakuClient::EndXmlRecording() {
    std::lock_guard lock(xmlMu_);
    if (xmlOut_.is_open()) {
        xmlOut_ << "</i>\n";
        xmlOut_.flush();
        xmlOut_.close();
    }
}

void LiveDanmakuClient::WriteDanmakuXml(const std::string& text, double offsetSec, int mode, int fontSize, int color, int64_t timestamp, const std::string& uidHash) {
    std::lock_guard lock(xmlMu_);
    if (!xmlOut_.is_open()) return;
    if (offsetSec < 0) offsetSec = 0;
    char attrs[256]{};
    std::snprintf(attrs, sizeof(attrs), "%.3f,%d,%d,%d,%lld,0,%s,0",
                  offsetSec, mode, fontSize, color, static_cast<long long>(timestamp), uidHash.c_str());
    xmlOut_ << "<d p=\"" << attrs << "\">" << XmlEscape(text) << "</d>\n";
}

void LiveDanmakuClient::HandleJsonCommand(const std::string& jsonText) {
    try {
        auto j = nlohmann::json::parse(jsonText);
        std::string cmd = j.value("cmd", "");
        if (cmd == "LIVE") {
            if (callbacks_.onLiveStarted) callbacks_.onLiveStarted();
        } else if (cmd == "PREPARING" || cmd == "ROUND") {
            if (callbacks_.onLiveEnded) callbacks_.onLiveEnded();
        } else if (cmd == "ROOM_CHANGE") {
            if (j.contains("data") && j["data"].is_object()) {
                std::string newTitle = j["data"].value("title", "");
                if (!newTitle.empty() && callbacks_.onTitleChanged) callbacks_.onTitleChanged(newTitle);
            }
        } else if (StartsWith(cmd, "DANMU_MSG")) {
            if (j.contains("info") && j["info"].is_array() && j["info"].size() >= 3) {
                std::string text = j["info"][1].is_string() ? j["info"][1].get<std::string>() : "";
                int mode = 1, fontSize = 25, color = 16777215;
                if (j["info"][0].is_array() && j["info"][0].size() >= 4) {
                    if (j["info"][0][1].is_number_integer()) mode = j["info"][0][1].get<int>();
                    if (j["info"][0][2].is_number_integer()) fontSize = j["info"][0][2].get<int>();
                    if (j["info"][0][3].is_number_integer()) color = j["info"][0][3].get<int>();
                }
                int64_t nowMs = UnixNowMillis();
                double offsetSec = static_cast<double>(nowMs - xmlStartMs_) / 1000.0;
                WriteDanmakuXml(text, offsetSec, mode, fontSize, color, nowMs / 1000, "0");
            }
        }
    } catch (...) {}
}

void LiveDanmakuClient::RunLoop() {
    while (!stopping_.load()) {
        std::string host = "broadcastlv.chat.bilibili.com";
        int port = 443;
        std::string token;
        try {
            HttpRequest infoReq;
            infoReq.url = "https://api.live.bilibili.com/xlive/web-room/v1/index/getDanmuInfo?id=" + std::to_string(roomId_) + "&type=0";
            infoReq.referer = "https://live.bilibili.com/";
            infoReq.cookie = cookie_;
            auto resp = HttpClient::Send(infoReq, &stopping_);
            if (resp.statusCode == 200) {
                auto root = nlohmann::json::parse(resp.body);
                if (root.value("code", -1) == 0 && root.contains("data") && root["data"].is_object()) {
                    const auto& d = root["data"];
                    token = d.value("token", "");
                    if (d.contains("host_list") && d["host_list"].is_array() && !d["host_list"].empty()) {
                        host = d["host_list"][0].value("host", host);
                        port = d["host_list"][0].value("wss_port", 443);
                    }
                }
            }
        } catch (...) {}

        HINTERNET hSession = WinHttpOpen(L"BiliDesktop/1.0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession) { std::this_thread::sleep_for(std::chrono::seconds(5)); continue; }
        WinHttpSetTimeouts(hSession, 10000, 10000, 10000, 15000);

        HINTERNET hConnect = WinHttpConnect(hSession, ToWide(host).c_str(), static_cast<INTERNET_PORT>(port), 0);
        HINTERNET hReq = hConnect ? WinHttpOpenRequest(hConnect, L"GET", L"/sub", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
        HINTERNET hWs = nullptr;

        if (hReq && WinHttpSetOption(hReq, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) &&
            WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hReq, nullptr)) {
            hWs = WinHttpWebSocketCompleteUpgrade(hReq, 0);
        }
        if (hReq) WinHttpCloseHandle(hReq);

        if (hWs) {
            nlohmann::json auth = {
                {"uid", 0},
                {"roomid", roomId_},
                {"protover", 2},
                {"platform", "web"},
                {"type", 2},
                {"key", token},
            };
            auto authPkt = MakePacket(7, auth.dump());
            WinHttpWebSocketSend(hWs, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE, authPkt.data(), static_cast<DWORD>(authPkt.size()));

            auto lastHb = std::chrono::steady_clock::now();
            std::vector<uint8_t> msgBuf;
            uint8_t chunk[8192];

            while (!stopping_.load()) {
                auto now = std::chrono::steady_clock::now();
                if (now - lastHb >= std::chrono::seconds(28)) {
                    auto hb = MakePacket(2, "[object Object]");
                    if (WinHttpWebSocketSend(hWs, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE, hb.data(), static_cast<DWORD>(hb.size())) != ERROR_SUCCESS) break;
                    lastHb = now;
                }

                DWORD bytesRead = 0;
                WINHTTP_WEB_SOCKET_BUFFER_TYPE bufType{};
                DWORD rc = WinHttpWebSocketReceive(hWs, chunk, sizeof(chunk), &bytesRead, &bufType);
                if (rc == ERROR_WINHTTP_TIMEOUT) continue;
                if (rc != ERROR_SUCCESS || bufType == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;

                msgBuf.insert(msgBuf.end(), chunk, chunk + bytesRead);
                if (bufType == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE || bufType == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
                    continue;
                }

                std::function<void(const uint8_t*, size_t)> parseFrames = [&](const uint8_t* p, size_t len) {
                    size_t off = 0;
                    while (off + 16 <= len) {
                        uint32_t pktLen = ReadBE32(p + off);
                        uint16_t hdrLen = ReadBE16(p + off + 4);
                        uint16_t ver = ReadBE16(p + off + 6);
                        uint32_t op = ReadBE32(p + off + 8);
                        if (pktLen < hdrLen || off + pktLen > len) break;
                        const uint8_t* payload = p + off + hdrLen;
                        size_t payloadLen = pktLen - hdrLen;
                        if (op == 5) {
                            if (ver == 0) {
                                HandleJsonCommand(std::string(reinterpret_cast<const char*>(payload), payloadLen));
                            } else if (ver == 2) {
                                std::vector<uint8_t> inflated;
                                if (ZlibInflate(payload, payloadLen, inflated)) {
                                    parseFrames(inflated.data(), inflated.size());
                                }
                            }
                        }
                        off += pktLen;
                    }
                };
                parseFrames(msgBuf.data(), msgBuf.size());
                msgBuf.clear();
            }
            WinHttpWebSocketClose(hWs, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            WinHttpCloseHandle(hWs);
        }
        if (hConnect) WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);

        for (int i = 0; i < 50 && !stopping_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

} // namespace bili
