#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace bili {

enum class StartupState { Disabled, Enabled, OtherVersion, Other };

class IStartupValueStore {
public:
    virtual ~IStartupValueStore() = default;
    virtual std::optional<std::string> Read(bool& isString) = 0;
    virtual void Write(const std::string& command) = 0;
    virtual void Delete() = 0;
};

class WindowsStartupStore : public IStartupValueStore {
public:
    explicit WindowsStartupStore(
        std::wstring keyPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        std::wstring valueName = L"BiliDesktop");
    std::optional<std::string> Read(bool& isString) override;
    void Write(const std::string& command) override;
    void Delete() override;

private:
    std::wstring keyPath_;
    std::wstring valueName_;
};

class StartupRegistration {
public:
    static std::string CommandFor(const std::filesystem::path& executable);
    static StartupState GetState(IStartupValueStore& store, const std::filesystem::path& executable);
    static void SetEnabled(IStartupValueStore& store, const std::filesystem::path& executable, bool enabled);
};

} // namespace bili
