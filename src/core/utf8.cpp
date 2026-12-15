#include "core/utf8.hpp"

#include <bcrypt.h>
#include <shlobj.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>
#include <stdexcept>

namespace bili {

std::wstring ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string ToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string Trim(std::string_view s) {
    size_t start = 0;
    while (start < s.size() && static_cast<unsigned char>(s[start]) <= ' ') ++start;
    size_t end = s.size();
    while (end > start && static_cast<unsigned char>(s[end - 1]) <= ' ') --end;
    return std::string(s.substr(start, end - start));
}

std::string ToLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string ToUpperAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return out;
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

bool StartsWith(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool EndsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

std::string ReplaceAll(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::vector<std::string> Split(std::string_view s, char delim, bool skipEmpty) {
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t next = s.find(delim, pos);
        if (next == std::string_view::npos) {
            auto part = s.substr(pos);
            if (!skipEmpty || !part.empty()) parts.emplace_back(part);
            break;
        }
        auto part = s.substr(pos, next - pos);
        if (!skipEmpty || !part.empty()) parts.emplace_back(part);
        pos = next + 1;
    }
    return parts;
}

std::string UrlEncode(std::string_view value) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3 / 2);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

static void AppendUtf8CodePoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string HtmlDecode(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '&') {
            size_t semi = value.find(';', i + 1);
            if (semi != std::string_view::npos && semi - i <= 12) {
                auto entity = value.substr(i + 1, semi - i - 1);
                if (entity == "amp") { out.push_back('&'); i = semi; continue; }
                if (entity == "lt") { out.push_back('<'); i = semi; continue; }
                if (entity == "gt") { out.push_back('>'); i = semi; continue; }
                if (entity == "quot") { out.push_back('"'); i = semi; continue; }
                if (entity == "apos" || entity == "#39") { out.push_back('\''); i = semi; continue; }
                if (entity == "nbsp") { out.push_back(' '); i = semi; continue; }
                if (!entity.empty() && entity[0] == '#') {
                    try {
                        uint32_t cp = 0;
                        if (entity.size() > 2 && (entity[1] == 'x' || entity[1] == 'X')) {
                            cp = static_cast<uint32_t>(std::stoul(std::string(entity.substr(2)), nullptr, 16));
                        } else {
                            cp = static_cast<uint32_t>(std::stoul(std::string(entity.substr(1)), nullptr, 10));
                        }
                        if (cp > 0 && cp <= 0x10FFFF) {
                            AppendUtf8CodePoint(out, cp);
                            i = semi;
                            continue;
                        }
                    } catch (...) {}
                }
            }
        }
        out.push_back(value[i]);
    }
    return out;
}

std::string StripEmTags(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size();) {
        if (value[i] == '<') {
            size_t j = i + 1;
            bool closing = false;
            if (j < value.size() && value[j] == '/') { closing = true; ++j; }
            if (j + 2 <= value.size() &&
                (value[j] == 'e' || value[j] == 'E') &&
                (value[j + 1] == 'm' || value[j + 1] == 'M')) {
                size_t after = j + 2;
                if (after < value.size() && (value[after] == '>' || (!closing && (value[after] == ' ' || value[after] == '\t')))) {
                    size_t close = value.find('>', after);
                    if (close != std::string_view::npos) {
                        i = close + 1;
                        continue;
                    }
                }
            }
        }
        out.push_back(value[i++]);
    }
    return out;
}

static std::array<uint8_t, 16> RandomUuidBytes() {
    std::array<uint8_t, 16> b{};
    if (BCryptGenRandom(nullptr, b.data(), static_cast<ULONG>(b.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        std::random_device rd;
        for (auto& x : b) x = static_cast<uint8_t>(rd());
    }
    b[6] = static_cast<uint8_t>((b[6] & 0x0F) | 0x40);
    b[8] = static_cast<uint8_t>((b[8] & 0x3F) | 0x80);
    return b;
}

std::string NewUuidHex() {
    auto b = RandomUuidBytes();
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (uint8_t v : b) {
        out.push_back(hex[v >> 4]);
        out.push_back(hex[v & 0x0F]);
    }
    return out;
}

std::string NewUuidDashed() {
    auto h = NewUuidHex();
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20, 12);
}

int64_t UnixNowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

int64_t UnixNowMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string FormatLocalTime(int64_t unixSeconds, const char* fmt) {
    std::time_t t = static_cast<std::time_t>(unixSeconds);
    std::tm tmLocal{};
    if (localtime_s(&tmLocal, &t) != 0) return "";
    char buf[128]{};
    if (std::strftime(buf, sizeof(buf), fmt, &tmLocal) == 0) return "";
    return buf;
}

std::string FormatIsoUtc(int64_t unixSeconds) {
    std::time_t t = static_cast<std::time_t>(unixSeconds);
    std::tm tmUtc{};
    if (gmtime_s(&tmUtc, &t) != 0) return "1970-01-01T00:00:00Z";
    char buf[64]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmUtc);
    return buf;
}

std::optional<int64_t> ParseIsoTimestamp(std::string_view iso) {
    if (iso.size() < 19) return std::nullopt;
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (std::sscanf(std::string(iso.substr(0, 19)).c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) {
        return std::nullopt;
    }
    std::tm tmUtc{};
    tmUtc.tm_year = y - 1900;
    tmUtc.tm_mon = mo - 1;
    tmUtc.tm_mday = d;
    tmUtc.tm_hour = h;
    tmUtc.tm_min = mi;
    tmUtc.tm_sec = s;
    std::time_t t = _mkgmtime(&tmUtc);
    if (t == -1) return std::nullopt;
    int64_t result = static_cast<int64_t>(t);
    // Optional timezone offset like +08:00 or -05:00
    size_t tzPos = iso.find_first_of("+-", 19);
    if (tzPos != std::string_view::npos && tzPos + 6 <= iso.size()) {
        int tzh = 0, tzm = 0;
        if (std::sscanf(std::string(iso.substr(tzPos + 1, 5)).c_str(), "%d:%d", &tzh, &tzm) == 2) {
            int64_t offsetSec = (tzh * 60 + tzm) * 60;
            if (iso[tzPos] == '+') result -= offsetSec;
            else result += offsetSec;
        }
    }
    return result;
}

static std::string HashBytes(LPCWSTR algId, const void* data, size_t size, bool upper) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, algId, nullptr, 0) != 0) {
        throw std::runtime_error("BCryptOpenAlgorithmProvider failed");
    }
    DWORD hashLen = 0, cbData = 0;
    BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0);
    std::vector<uint8_t> hash(hashLen);
    if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) != 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptCreateHash failed");
    }
    if (size > 0) {
        BCryptHashData(hHash, const_cast<PUCHAR>(static_cast<const uint8_t*>(data)), static_cast<ULONG>(size), 0);
    }
    BCryptFinishHash(hHash, hash.data(), hashLen, 0);
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);

    const char* hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    out.reserve(hash.size() * 2);
    for (uint8_t b : hash) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 0x0F]);
    }
    return out;
}

std::string Sha256HexLower(const void* data, size_t size) {
    return HashBytes(BCRYPT_SHA256_ALGORITHM, data, size, false);
}

std::string Sha256HexUpper(const void* data, size_t size) {
    return HashBytes(BCRYPT_SHA256_ALGORITHM, data, size, true);
}

std::string Md5HexLower(const void* data, size_t size) {
    return HashBytes(BCRYPT_MD5_ALGORITHM, data, size, false);
}

std::string Sha256FileHexLower(const std::filesystem::path& path) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        throw std::runtime_error("BCryptOpenAlgorithmProvider failed");
    }
    DWORD hashLen = 0, cbData = 0;
    BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0);
    std::vector<uint8_t> hash(hashLen);
    if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) != 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptCreateHash failed");
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        BCryptDestroyHash(hHash);
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("Failed to open file for SHA-256");
    }
    std::vector<char> buf(65536);
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        auto n = in.gcount();
        if (n > 0) {
            BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(n), 0);
        }
    }
    BCryptFinishHash(hHash, hash.data(), hashLen, 0);
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);

    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(hash.size() * 2);
    for (uint8_t b : hash) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 0x0F]);
    }
    return out;
}

static std::filesystem::path KnownFolderPath(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
        std::filesystem::path result(p);
        CoTaskMemFree(p);
        return result;
    }
    return {};
}

std::filesystem::path LocalAppDataDir() {
    auto p = KnownFolderPath(FOLDERID_LocalAppData);
    if (!p.empty()) return p;
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::filesystem::path(buf);
    return std::filesystem::temp_directory_path();
}

std::filesystem::path MyVideosDir() {
    return KnownFolderPath(FOLDERID_Videos);
}

std::filesystem::path UserProfileDir() {
    auto p = KnownFolderPath(FOLDERID_Profile);
    if (!p.empty()) return p;
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::filesystem::path(buf);
    return LocalAppDataDir();
}

std::filesystem::path ExecutablePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf);
        }
        buf.resize(buf.size() * 2);
    }
}

std::filesystem::path ExecutableDir() {
    return ExecutablePath().parent_path();
}

std::string ReadAllTextUtf8(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Unable to open file for reading");
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    return text;
}

std::vector<uint8_t> ReadAllBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Unable to open file for reading");
    auto sz = in.tellg();
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> out(static_cast<size_t>(sz));
    if (sz > 0) in.read(reinterpret_cast<char*>(out.data()), sz);
    return out;
}

void WriteAllBytesAtomic(const std::filesystem::path& path, const void* data, size_t size) {
    auto parent = path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);
    auto temp = path;
    temp += L"." + ToWide(NewUuidHex()) + L".tmp";
    try {
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out) throw std::runtime_error("Unable to create temporary file");
            if (size > 0) out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
            out.flush();
            if (!out) throw std::runtime_error("Unable to write temporary file");
        }
        if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw std::runtime_error("Unable to replace destination file");
        }
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(temp, ec);
        throw;
    }
}

void WriteAllTextAtomic(const std::filesystem::path& path, std::string_view text) {
    WriteAllBytesAtomic(path, text.data(), text.size());
}

void AppendLineUtf8(const std::filesystem::path& path, std::string_view line) {
    auto parent = path.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);
    std::ofstream out(path, std::ios::binary | std::ios::app);
    if (!out) throw std::runtime_error("Unable to append file");
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.write("\n", 1);
    out.flush();
}

std::string PathToUtf8(const std::filesystem::path& p) {
    return ToUtf8(p.wstring());
}

std::filesystem::path PathFromUtf8(std::string_view s) {
    return std::filesystem::path(ToWide(s));
}

} // namespace bili
