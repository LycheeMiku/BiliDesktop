#include "core/credential_store.hpp"
#include "core/utf8.hpp"

#include <dpapi.h>
#include <json.hpp>
#include <set>
#include <stdexcept>

namespace bili {

namespace {
constexpr std::string_view kV1Prefix = "BiliDesktopCredentialV1\n";
constexpr std::string_view kV2Prefix = "BiliDesktopCredentialV2\n";

bool ValidCredential(const StoredCredential& c) {
    return !Trim(c.cookie).empty() && c.cookie.find('\r') == std::string::npos && c.cookie.find('\n') == std::string::npos;
}

void ValidateAccounts(const SavedBiliAccounts& saved) {
    std::set<int64_t> mids;
    for (const auto& acc : saved.accounts) {
        if (acc.mid <= 0 || Trim(acc.name).empty() || !ValidCredential(acc.credential) || !mids.insert(acc.mid).second) {
            throw std::runtime_error("保存的登录信息格式无效。");
        }
    }
    if (saved.activeMid.has_value() && mids.find(*saved.activeMid) == mids.end()) {
        throw std::runtime_error("保存的登录信息格式无效。");
    }
}

nlohmann::json CredentialToJson(const StoredCredential& c) {
    nlohmann::json j = {{"Cookie", c.cookie}};
    if (c.expiresUnix.has_value()) j["Expires"] = FormatIsoUtc(*c.expiresUnix);
    else j["Expires"] = nullptr;
    return j;
}

StoredCredential CredentialFromJson(const nlohmann::json& j) {
    StoredCredential c;
    if (!j.is_object() || !j.contains("Cookie") || !j["Cookie"].is_string()) {
        throw std::runtime_error("保存的登录信息格式无效。");
    }
    c.cookie = j["Cookie"].get<std::string>();
    if (j.contains("Expires") && j["Expires"].is_string()) {
        c.expiresUnix = ParseIsoTimestamp(j["Expires"].get<std::string>());
    }
    return c;
}

void WriteEncrypted(std::string payload, const std::optional<std::filesystem::path>& file) {
    auto path = file.value_or(CredentialStore::DefaultPath());
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(payload.data());
    inBlob.cbData = static_cast<DWORD>(payload.size());
    DATA_BLOB outBlob{};
    BOOL ok = CryptProtectData(&inBlob, nullptr, nullptr, nullptr, nullptr, 0, &outBlob);
    SecureZeroMemory(payload.data(), payload.size());
    if (!ok) throw std::runtime_error("DPAPI encryption failed");
    try {
        WriteAllBytesAtomic(path, outBlob.pbData, outBlob.cbData);
    } catch (...) {
        LocalFree(outBlob.pbData);
        throw;
    }
    LocalFree(outBlob.pbData);
}
} // namespace

std::filesystem::path CredentialStore::DefaultPath() {
    return LocalAppDataDir() / L"BiliDesktop" / L"account.dat";
}

void CredentialStore::Save(const std::string& cookie, const std::optional<std::filesystem::path>& file, std::optional<int64_t> expiresUnix) {
    StoredCredential c{cookie, expiresUnix};
    if (!ValidCredential(c)) throw std::invalid_argument("Cookie 必须为单行。");
    WriteEncrypted(std::string(kV1Prefix) + CredentialToJson(c).dump(), file);
}

void CredentialStore::SaveAccounts(const SavedBiliAccounts& accounts, const std::optional<std::filesystem::path>& file) {
    ValidateAccounts(accounts);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& a : accounts.accounts) {
        arr.push_back({
            {"Mid", a.mid},
            {"Name", a.name},
            {"Credential", CredentialToJson(a.credential)},
        });
    }
    nlohmann::json root = {
        {"ActiveMid", accounts.activeMid.has_value() ? nlohmann::json(*accounts.activeMid) : nlohmann::json(nullptr)},
        {"Accounts", arr},
    };
    WriteEncrypted(std::string(kV2Prefix) + root.dump(), file);
}

std::optional<StoredCredential> CredentialStore::LoadCredential(const std::optional<std::filesystem::path>& file) {
    auto [saved, legacy] = LoadAccounts(file);
    if (saved.activeMid.has_value()) {
        for (const auto& acc : saved.accounts) {
            if (acc.mid == *saved.activeMid) return acc.credential;
        }
    }
    return legacy;
}

std::pair<SavedBiliAccounts, std::optional<StoredCredential>> CredentialStore::LoadAccounts(const std::optional<std::filesystem::path>& file) {
    auto path = file.value_or(CredentialStore::DefaultPath());
    SavedBiliAccounts empty;
    if (!std::filesystem::exists(path)) return {empty, std::nullopt};
    auto encrypted = ReadAllBytes(path);
    DATA_BLOB inBlob{};
    inBlob.pbData = encrypted.data();
    inBlob.cbData = static_cast<DWORD>(encrypted.size());
    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, 0, &outBlob)) {
        throw std::runtime_error("无法解密保存的登录信息。");
    }
    std::string value(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
    SecureZeroMemory(outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);

    auto wipe = [&] { SecureZeroMemory(value.data(), value.size()); };
    try {
        if (StartsWith(value, kV2Prefix)) {
            auto j = nlohmann::json::parse(value.substr(kV2Prefix.size()));
            SavedBiliAccounts saved;
            if (j.contains("ActiveMid") && j["ActiveMid"].is_number_integer()) {
                saved.activeMid = j["ActiveMid"].get<int64_t>();
            }
            if (!j.contains("Accounts") || !j["Accounts"].is_array()) {
                throw std::runtime_error("保存的登录信息格式无效。");
            }
            for (const auto& item : j["Accounts"]) {
                SavedBiliAccount acc;
                acc.mid = item.at("Mid").get<int64_t>();
                acc.name = item.at("Name").get<std::string>();
                acc.credential = CredentialFromJson(item.at("Credential"));
                saved.accounts.push_back(std::move(acc));
            }
            ValidateAccounts(saved);
            wipe();
            return {saved, std::nullopt};
        }
        StoredCredential cred;
        if (StartsWith(value, kV1Prefix)) {
            cred = CredentialFromJson(nlohmann::json::parse(value.substr(kV1Prefix.size())));
        } else {
            cred.cookie = value;
        }
        if (!ValidCredential(cred)) throw std::runtime_error("保存的登录信息格式无效。");
        wipe();
        return {empty, cred};
    } catch (...) {
        wipe();
        throw;
    }
}

void CredentialStore::Delete(const std::optional<std::filesystem::path>& file) {
    auto path = file.value_or(DefaultPath());
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

} // namespace bili
