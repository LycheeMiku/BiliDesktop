#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace bili {

struct LiveEvent {
    std::string kind;
    std::string sessionId;
    int roomId = 0;
    int64_t timeUnix = 0;
    std::optional<std::string> path;
};

class LiveSessionGrouping {
public:
    static std::vector<std::string> RelatedSessions(const std::vector<LiveEvent>& events, int roomId, const std::string& lastSession, int64_t maxGapSeconds);
    static std::vector<std::string> RelatedFiles(const std::vector<LiveEvent>& events, int roomId, const std::string& lastSession, int64_t maxGapSeconds);
};

class LiveMerge {
public:
    static void Merge(const std::vector<std::string>& files, const std::filesystem::path& destination, const std::atomic<bool>* cancel = nullptr);
};

} // namespace bili
