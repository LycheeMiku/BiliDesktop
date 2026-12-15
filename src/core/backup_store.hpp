#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace bili {

struct FavoriteFolder;

struct BackupRule {
    int64_t id = 0;
    int64_t accountId = 0;
    int64_t folderId = 0;
    std::string folderTitle;
    std::string directory;
    int intervalMinutes = 60;
    bool enabled = true;
    int64_t nextRun = 0;
    std::string status = "等待检查";
};

enum class KeywordMatchMode { Any, All };

struct KeywordRule {
    int64_t id = 0;
    std::string keyword;
    int64_t sinceUnix = 0;
    std::string directory;
    int intervalMinutes = 15;
    bool enabled = true;
    int64_t nextRun = 0;
    std::string status = "等待检查";
    std::vector<std::string> terms;
    KeywordMatchMode matchMode = KeywordMatchMode::Any;
    int intervalSeconds = 0;
    int queryDelayMs = 250;

    std::string SinceDisplay() const;
    std::string KeywordsDisplay() const;
    std::string ModeDisplay() const;
    int EffectiveIntervalSeconds() const;
    std::string IntervalDisplay() const;
    std::string RateDisplay() const;
};

class BackupStore {
public:
    explicit BackupStore(std::optional<std::filesystem::path> databasePath = std::nullopt);

    std::vector<BackupRule> List();
    void Add(int64_t accountId, const FavoriteFolder& folder, const std::string& directory, int minutes);
    int AddMany(int64_t accountId, const std::vector<FavoriteFolder>& folders, const std::string& directory, int minutes);
    void SetEnabled(int64_t id, bool enabled);
    void Remove(int64_t id);
    void RunNow(int64_t id);
    bool Enabled(int64_t id);
    void SetStatus(int64_t id, const std::string& status, std::optional<int64_t> nextRun = std::nullopt);
    bool IsCompleted(int64_t id, const std::string& bvid, int64_t cid);
    std::optional<std::string> CompletedPath(int64_t id, const std::string& bvid, int64_t cid);
    std::vector<std::string> CompletedPaths(int64_t id);
    void ForgetFavoriteFile(int64_t accountId, int64_t folderId, const std::string& path);
    std::optional<std::string> FavoriteFile(int64_t accountId, int64_t folderId, const std::string& bvid, int64_t cid);
    void RecordFavoriteFile(int64_t accountId, int64_t folderId, const std::string& bvid, int64_t cid, const std::string& path);
    void MarkCompleted(int64_t id, const std::string& bvid, int64_t cid, const std::string& path);

    std::vector<KeywordRule> ListKeywords();
    void AddKeyword(const std::vector<std::string>& keywords, int64_t sinceUnix, const std::string& directory, int seconds, KeywordMatchMode mode, int queryDelayMs);
    void SetKeywordEnabled(int64_t id, bool enabled);
    void RemoveKeyword(int64_t id);
    void RunKeywordNow(int64_t id);
    bool KeywordEnabled(int64_t id);
    void SetKeywordStatus(int64_t id, const std::string& status, std::optional<int64_t> nextRun = std::nullopt);
    bool KeywordCompleted(int64_t id, const std::string& bvid, int64_t cid);
    bool KeywordHasAnyCompleted(int64_t id, const std::string& bvid);
    void MarkKeywordCompleted(int64_t id, const std::string& bvid, int64_t cid, const std::string& path);

private:
    std::string dbPathUtf8_;
    std::mutex mutex_;
};

} // namespace bili
