#include "core/startup_registration.hpp"
#include "core/utf8.hpp"

#include <windows.h>
#include <winver.h>
#include <stdexcept>
#include <vector>

namespace bili {

WindowsStartupStore::WindowsStartupStore(std::wstring keyPath, std::wstring valueName)
    : keyPath_(std::move(keyPath)), valueName_(std::move(valueName)) {}

std::optional<std::string> WindowsStartupStore::Read(bool& isString) {
    isString = false;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, keyPath_.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    DWORD type = 0, cb = 0;
    LONG rc = RegQueryValueExW(hKey, valueName_.c_str(), nullptr, &type, nullptr, &cb);
    if (rc != ERROR_SUCCESS) {
        RegCloseKey(hKey);
        return std::nullopt;
    }
    if (type != REG_SZ) {
        RegCloseKey(hKey);
        return std::string(); // exists, not REG_SZ
    }
    isString = true;
    std::wstring buf(cb / sizeof(wchar_t) + 1, L'\0');
    rc = RegQueryValueExW(hKey, valueName_.c_str(), nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &cb);
    RegCloseKey(hKey);
    if (rc != ERROR_SUCCESS) return std::nullopt;
    size_t len = wcsnlen(buf.c_str(), buf.size());
    buf.resize(len);
    return ToUtf8(buf);
}

void WindowsStartupStore::Write(const std::string& command) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, keyPath_.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        throw std::runtime_error("无法打开启动项。");
    }
    std::wstring wide = ToWide(command);
    LONG rc = RegSetValueExW(hKey, valueName_.c_str(), 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(wide.c_str()),
                             static_cast<DWORD>((wide.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(hKey);
    if (rc != ERROR_SUCCESS) throw std::runtime_error("无法写入启动项。");
}

void WindowsStartupStore::Delete() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, keyPath_.c_str(), 0, KEY_WRITE, &hKey) != ERROR_SUCCESS) return;
    RegDeleteValueW(hKey, valueName_.c_str());
    RegCloseKey(hKey);
}

std::string StartupRegistration::CommandFor(const std::filesystem::path& executable) {
    std::string utf8 = PathToUtf8(executable);
    if (Trim(utf8).empty() || !executable.is_absolute() ||
        utf8.find_first_of("\"\r\n") != std::string::npos ||
        !EqualsIgnoreCaseAscii(ToUtf8(executable.extension().wstring()), ".exe")) {
        throw std::invalid_argument("无法确定当前程序路径。");
    }
    auto full = std::filesystem::weakly_canonical(executable);
    if (full.empty()) full = executable;
    return "\"" + PathToUtf8(full) + "\" --background";
}

static bool IsBiliDesktopBinary(const std::filesystem::path& path) {
    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0) return false;
    std::vector<uint8_t> buf(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data())) return false;

    struct LangCodePage { WORD lang; WORD cp; };
    LangCodePage* trans = nullptr;
    UINT cbTrans = 0;
    if (!VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&trans), &cbTrans) ||
        cbTrans < sizeof(LangCodePage)) {
        return false;
    }

    auto queryStr = [&](const wchar_t* name) -> std::string {
        wchar_t subBlock[128]{};
        swprintf_s(subBlock, L"\\StringFileInfo\\%04x%04x\\%s", trans[0].lang, trans[0].cp, name);
        wchar_t* val = nullptr;
        UINT len = 0;
        if (VerQueryValueW(buf.data(), subBlock, reinterpret_cast<void**>(&val), &len) && val && len > 0) {
            return ToUtf8(std::wstring_view(val, wcsnlen(val, len)));
        }
        return {};
    };

    auto prod = queryStr(L"ProductName");
    auto orig = queryStr(L"OriginalFilename");
    if (!EqualsIgnoreCaseAscii(prod, "BiliDesktop")) return false;
    return EqualsIgnoreCaseAscii(orig, "BiliDesktop.exe") || EqualsIgnoreCaseAscii(orig, "BiliDesktop.dll");
}

StartupState StartupRegistration::GetState(IStartupValueStore& store, const std::filesystem::path& executable) {
    auto expected = CommandFor(executable);
    bool isString = false;
    auto val = store.Read(isString);
    if (!val.has_value()) return StartupState::Disabled;
    if (!isString) return StartupState::Other;
    const std::string& actual = *val;
    if (EqualsIgnoreCaseAscii(actual, expected)) return StartupState::Enabled;

    constexpr std::string_view suffix = "\" --background";
    if (actual.size() <= suffix.size() + 1 || actual.front() != '"' ||
        !EqualsIgnoreCaseAscii(std::string_view(actual).substr(actual.size() - suffix.size()), suffix)) {
        return StartupState::Other;
    }
    std::string prev = actual.substr(1, actual.size() - suffix.size() - 1);
    if (prev.find_first_of("\"\r\n\0", 0, 4) != std::string::npos) return StartupState::Other;
    auto prevPath = PathFromUtf8(prev);
    if (!prevPath.is_absolute() || !EqualsIgnoreCaseAscii(ToUtf8(prevPath.filename().wstring()), "BiliDesktop.exe")) {
        return StartupState::Other;
    }
    std::error_code ec;
    if (std::filesystem::exists(prevPath, ec)) {
        if (!IsBiliDesktopBinary(prevPath)) return StartupState::Other;
    }
    return StartupState::OtherVersion;
}

void StartupRegistration::SetEnabled(IStartupValueStore& store, const std::filesystem::path& executable, bool enabled) {
    auto state = GetState(store, executable);
    if (state == StartupState::Other) throw std::runtime_error("启动项被其他版本占用。");
    if (enabled && (state == StartupState::Disabled || state == StartupState::OtherVersion)) {
        store.Write(CommandFor(executable));
    } else if (!enabled && state == StartupState::Enabled) {
        store.Delete();
    }
}

} // namespace bili
