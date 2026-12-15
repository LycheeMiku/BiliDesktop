#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bili {

struct AvailableRelease {
    std::string version;
    int64_t publishedUnix = 0;
    std::string notes;

    std::string GithubUrl() const;
    static std::string AlternateUrl();
};

class UpdateChecker {
public:
    static bool IsMainlandTimeZone(std::string_view zoneId);
    static std::string CurrentTimeZoneId();
    static std::vector<std::string> Sources(std::string_view zoneId);
    static std::optional<AvailableRelease> ParseReleases(const std::string& jsonText, const std::string& currentVersion);
    static std::optional<AvailableRelease> Check(const std::string& zoneId, const std::atomic<bool>* cancel = nullptr);
};

} // namespace bili
