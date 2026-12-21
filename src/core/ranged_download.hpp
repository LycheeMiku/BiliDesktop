#pragma once

#include "core/aria2_session.hpp"
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace bili {

enum class RangedDownloadResult {
    Completed,
    FallbackRequired,
};

class RangedDownloader {
public:
    static RangedDownloadResult Download(
        const std::vector<std::string>& urls,
        const std::filesystem::path& destination,
        const std::function<void(const std::string&)>& progress,
        const std::string& label,
        const std::string& userAgent,
        int connections = 8,
        TransferControl* control = nullptr);
};

} // namespace bili
