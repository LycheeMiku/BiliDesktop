#include "core/app_settings.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"

#include <json.hpp>
#include <stdexcept>

namespace bili {

namespace {
std::optional<std::filesystem::path> g_settingsOverride;
}

std::string UserAgentPreset::DisplayName() const {
    return value.has_value() ? label : Localizer::Translate("自定义");
}

const std::vector<UserAgentPreset>& GetUserAgentPresets() {
    static const std::vector<UserAgentPreset> presets = {
        {"Windows · Chrome", kDefaultUserAgent},
        {"Windows · Firefox", "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:132.0) Gecko/20100101 Firefox/132.0"},
        {"Windows · Edge", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0"},
        {"Android · Chrome", "Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36"},
        {"Android · Firefox", "Mozilla/5.0 (Android 14; Mobile; rv:132.0) Gecko/132.0 Firefox/132.0"},
        {"iOS · iPhone Safari", "Mozilla/5.0 (iPhone; CPU iPhone OS 17_6 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.6 Mobile/15E148 Safari/604.1"},
        {"iPadOS · Safari", "Mozilla/5.0 (iPad; CPU OS 17_6 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.6 Mobile/15E148 Safari/604.1"},
        {"macOS · Safari", "Mozilla/5.0 (Macintosh; Intel Mac OS X 14_6) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/17.6 Safari/605.1.15"},
        {"macOS · Chrome", "Mozilla/5.0 (Macintosh; Intel Mac OS X 14_6) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
        {"macOS · Apple Silicon Chrome", "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
        {"Linux · Chrome", "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
        {"Linux · Firefox", "Mozilla/5.0 (X11; Linux x86_64; rv:132.0) Gecko/20100101 Firefox/132.0"},
        {"自定义", std::nullopt},
    };
    return presets;
}

void AppSettings::SetFileOverride(std::optional<std::filesystem::path> path) {
    g_settingsOverride = std::move(path);
}

std::filesystem::path AppSettings::FilePath() {
    if (g_settingsOverride) return *g_settingsOverride;
    return LocalAppDataDir() / L"BiliDesktop" / L"settings.json";
}

std::string AppSettings::IndependentDownloadDirectory() {
    auto videos = MyVideosDir();
    if (!videos.empty()) return PathToUtf8(videos);
    return PathToUtf8(UserProfileDir());
}

AppSettingsData AppSettings::LoadAll() {
    AppSettingsData d;
    d.downloadDirectory = IndependentDownloadDirectory();
    auto path = FilePath();
    if (!std::filesystem::exists(path)) return d;
    auto j = nlohmann::json::parse(ReadAllTextUtf8(path));
    if (j.contains("userAgent") && j["userAgent"].is_string()) {
        auto ua = j["userAgent"].get<std::string>();
        if (!ua.empty()) d.userAgent = ua;
    }
    if (j.contains("connections") && j["connections"].is_number_integer())
        d.transfer.connections = j["connections"].get<int>();
    if (j.contains("cacheMiB") && j["cacheMiB"].is_number_integer())
        d.transfer.cacheMiB = j["cacheMiB"].get<int>();
    if (j.contains("maxConcurrentTasks") && j["maxConcurrentTasks"].is_number_integer())
        d.transfer.maxConcurrentTasks = j["maxConcurrentTasks"].get<int>();
    if (j.contains("language") && j["language"].is_string()) {
        auto lang = j["language"].get<std::string>();
        d.language = (lang == "zh-TW" || lang == "en") ? lang : "zh-CN";
    }
    if (j.contains("downloadDirectory") && j["downloadDirectory"].is_string()) {
        auto dir = Trim(j["downloadDirectory"].get<std::string>());
        if (!dir.empty()) d.downloadDirectory = dir;
    }
    if (j.contains("allowBackground") && j["allowBackground"].is_boolean())
        d.allowBackground = j["allowBackground"].get<bool>();
    if (j.contains("useDefaultVideoDirectory") && j["useDefaultVideoDirectory"].is_boolean())
        d.useDefaultVideoDirectory = j["useDefaultVideoDirectory"].get<bool>();
    return d;
}

void AppSettings::SaveAll(const AppSettingsData& data) {
    if (data.language != "zh-CN" && data.language != "zh-TW" && data.language != "en") {
        throw std::invalid_argument("Unsupported language.");
    }
    nlohmann::json j = {
        {"userAgent", data.userAgent},
        {"connections", data.transfer.connections},
        {"cacheMiB", data.transfer.cacheMiB},
        {"maxConcurrentTasks", data.transfer.maxConcurrentTasks},
        {"language", data.language},
        {"downloadDirectory", data.downloadDirectory},
        {"allowBackground", data.allowBackground},
        {"useDefaultVideoDirectory", data.useDefaultVideoDirectory},
    };
    WriteAllTextAtomic(FilePath(), j.dump());
}

std::string AppSettings::LoadUserAgent() { return LoadAll().userAgent; }
TransferOptions AppSettings::LoadTransferOptions() { return LoadAll().transfer; }
std::string AppSettings::LoadDownloadDirectory() { return LoadAll().downloadDirectory; }
std::string AppSettings::LoadLanguage() { return LoadAll().language; }
bool AppSettings::LoadAllowBackground() { return LoadAll().allowBackground; }
bool AppSettings::LoadUseDefaultVideoDirectory() { return LoadAll().useDefaultVideoDirectory; }

} // namespace bili
