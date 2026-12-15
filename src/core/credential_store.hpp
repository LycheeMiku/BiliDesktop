#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bili {

struct StoredCredential {
    std::string cookie;
    std::optional<int64_t> expiresUnix; // UTC unix seconds
};

struct SavedBiliAccount {
    int64_t mid = 0;
    std::string name;
    StoredCredential credential;

    std::string Label() const { return name + " · UID " + std::to_string(mid); }
};

struct SavedBiliAccounts {
    std::optional<int64_t> activeMid;
    std::vector<SavedBiliAccount> accounts;
};

class CredentialStore {
public:
    static std::filesystem::path DefaultPath();
    static void Save(const std::string& cookie, const std::optional<std::filesystem::path>& file = std::nullopt, std::optional<int64_t> expiresUnix = std::nullopt);
    static void SaveAccounts(const SavedBiliAccounts& accounts, const std::optional<std::filesystem::path>& file = std::nullopt);
    static std::optional<StoredCredential> LoadCredential(const std::optional<std::filesystem::path>& file = std::nullopt);
    static std::pair<SavedBiliAccounts, std::optional<StoredCredential>> LoadAccounts(const std::optional<std::filesystem::path>& file = std::nullopt);
    static void Delete(const std::optional<std::filesystem::path>& file = std::nullopt);
};

} // namespace bili
