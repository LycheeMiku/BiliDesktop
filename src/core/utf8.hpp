#pragma once

#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bili {

std::wstring ToWide(std::string_view utf8);
std::string ToUtf8(std::wstring_view wide);

std::string Trim(std::string_view s);
std::string ToLowerAscii(std::string_view s);
std::string ToUpperAscii(std::string_view s);
bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b);
bool StartsWith(std::string_view s, std::string_view prefix);
bool EndsWith(std::string_view s, std::string_view suffix);
std::string ReplaceAll(std::string s, std::string_view from, std::string_view to);
std::vector<std::string> Split(std::string_view s, char delim, bool skipEmpty = false);

std::string UrlEncode(std::string_view value);
std::string HtmlDecode(std::string_view value);
std::string StripEmTags(std::string_view value);

std::string NewUuidHex();
std::string NewUuidDashed();
int64_t UnixNowSeconds();
int64_t UnixNowMillis();
std::string FormatLocalTime(int64_t unixSeconds, const char* fmt = "%Y-%m-%d %H:%M");
std::string FormatIsoUtc(int64_t unixSeconds);
std::optional<int64_t> ParseIsoTimestamp(std::string_view iso);

std::string Sha256HexLower(const void* data, size_t size);
std::string Sha256HexUpper(const void* data, size_t size);
std::string Sha256FileHexLower(const std::filesystem::path& path);
std::string Md5HexLower(const void* data, size_t size);

std::filesystem::path LocalAppDataDir();
std::filesystem::path MyVideosDir();
std::filesystem::path UserProfileDir();
std::filesystem::path ExecutablePath();
std::filesystem::path ExecutableDir();

std::string ReadAllTextUtf8(const std::filesystem::path& path);
std::vector<uint8_t> ReadAllBytes(const std::filesystem::path& path);
void WriteAllTextAtomic(const std::filesystem::path& path, std::string_view text);
void WriteAllBytesAtomic(const std::filesystem::path& path, const void* data, size_t size);
void AppendLineUtf8(const std::filesystem::path& path, std::string_view line);

std::string PathToUtf8(const std::filesystem::path& p);
std::filesystem::path PathFromUtf8(std::string_view s);

} // namespace bili
