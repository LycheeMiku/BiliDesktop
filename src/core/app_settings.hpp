#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace bili {

inline constexpr const char* kAppVersion = "v1.0.2";
inline constexpr const char* kDefaultUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

struct TransferOptions {
    int connections = 8;
    int cacheMiB = 16;
    int maxConcurrentTasks = 4; // 0 = unlimited
};

struct UserAgentPreset {
    std::string label;
    std::optional<std::string> value; // nullopt = Custom
    std::string DisplayName() const;
};

const std::vector<UserAgentPreset>& GetUserAgentPresets();

struct AppSettingsData {
    std::string userAgent = kDefaultUserAgent;
    TransferOptions transfer{};
    std::string language = "zh-CN";
    std::string downloadDirectory;
    bool allowBackground = false;
    bool useDefaultVideoDirectory = true;
};

class AppSettings {
public:
    static void SetFileOverride(std::optional<std::filesystem::path> path);
    static std::filesystem::path FilePath();
    static std::string IndependentDownloadDirectory();

    static AppSettingsData LoadAll();
    static void SaveAll(const AppSettingsData& data);

    static std::string LoadUserAgent();
    static TransferOptions LoadTransferOptions();
    static std::string LoadDownloadDirectory();
    static std::string LoadLanguage();
    static bool LoadAllowBackground();
    static bool LoadUseDefaultVideoDirectory();
};

} // namespace bili
