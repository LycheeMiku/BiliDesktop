#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>

namespace bili {

class MediaTools {
public:
    static std::filesystem::path InstallDirectory();
    static bool Installed(const std::filesystem::path& directory);
    static void Ensure(const std::function<void(const std::string&)>& progress = nullptr, const std::atomic<bool>* cancel = nullptr);
    static void InstallArchive(const std::filesystem::path& archive, const std::string& expectedHash, const std::filesystem::path& target, const std::atomic<bool>* cancel = nullptr);
};

} // namespace bili
