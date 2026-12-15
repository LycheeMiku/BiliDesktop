#include "core/backup_store.hpp"
#include "core/bili_api.hpp"
#include "core/sqlite_loader.hpp"
#include "core/utf8.hpp"

#include <json.hpp>
#include <algorithm>
#include <cstdio>
#include <set>
#include <stdexcept>

namespace bili {

namespace {

struct DbHandle {
    sqlite3* db = nullptr;
    explicit DbHandle(const std::string& path) {
        const auto& sql = GetSqliteApi();
        if (sql.open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
            std::string err = db ? sql.errmsg(db) : "sqlite3_open_v2 failed";
            if (db) sql.close(db);
            throw std::runtime_error(err);
        }
        sql.busy_timeout(db, 5000);
        sql.exec(db, "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);
    }
    ~DbHandle() {
        if (db) GetSqliteApi().close(db);
    }
    DbHandle(const DbHandle&) = delete;
    DbHandle& operator=(const DbHandle&) = delete;
};

struct StmtHandle {
    sqlite3_stmt* stmt = nullptr;
    StmtHandle(sqlite3* db, const char* zSql) {
        const auto& sql = GetSqliteApi();
        if (sql.prepare_v2(db, zSql, -1, &stmt, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sql.errmsg(db));
        }
    }
    ~StmtHandle() {
        if (stmt) GetSqliteApi().finalize(stmt);
    }
    StmtHandle(const StmtHandle&) = delete;
    StmtHandle& operator=(const StmtHandle&) = delete;
};

void ExecSql(sqlite3* db, const char* zSql) {
    const auto& sql = GetSqliteApi();
    char* err = nullptr;
    if (sql.exec(db, zSql, nullptr, nullptr, &err) != SQLITE_OK) {
        std::string msg = err ? err : sql.errmsg(db);
        if (err) sql.free(err);
        throw std::runtime_error(msg);
    }
}

std::string ColText(sqlite3_stmt* stmt, int col) {
    const auto& sql = GetSqliteApi();
    if (sql.column_type(stmt, col) == SQLITE_NULL) return {};
    const auto* p = sql.column_text(stmt, col);
    return p ? reinterpret_cast<const char*>(p) : "";
}

std::string NormalizeDirPath(const std::string& dir) {
    auto p = std::filesystem::absolute(PathFromUtf8(dir));
    std::string s = PathToUtf8(p);
    while (s.size() > 3 && (s.back() == '\\' || s.back() == '/')) s.pop_back();
    return s;
}

bool HasControlChar(std::string_view s) {
    for (unsigned char c : s) {
        if (c < 32 || c == 127) return true;
    }
    return false;
}

} // namespace

std::string KeywordRule::SinceDisplay() const {
    return FormatLocalTime(sinceUnix, "%Y-%m-%d %H:%M");
}

std::string KeywordRule::KeywordsDisplay() const {
    if (terms.empty()) return keyword;
    std::string out;
    for (size_t i = 0; i < terms.size(); ++i) {
        if (i > 0) out += " / ";
        out += terms[i];
    }
    return out;
}

std::string KeywordRule::ModeDisplay() const {
    return matchMode == KeywordMatchMode::All ? "必须全部" : "满足任意";
}

int KeywordRule::EffectiveIntervalSeconds() const {
    return intervalSeconds > 0 ? intervalSeconds : intervalMinutes * 60;
}

std::string KeywordRule::IntervalDisplay() const {
    int sec = EffectiveIntervalSeconds();
    int h = sec / 3600;
    int m = (sec % 3600) / 60;
    int s = sec % 60;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h, m, s);
    return buf;
}

std::string KeywordRule::RateDisplay() const {
    return queryDelayMs > 250 ? "更低" : "软件默认";
}

BackupStore::BackupStore(std::optional<std::filesystem::path> databasePath) {
    auto path = databasePath.value_or(LocalAppDataDir() / L"BiliDesktop" / L"backups.db");
    auto full = std::filesystem::absolute(path);
    if (!full.parent_path().empty()) std::filesystem::create_directories(full.parent_path());
    dbPathUtf8_ = PathToUtf8(full);

    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    ExecSql(db.db,
        "CREATE TABLE IF NOT EXISTS backup_rules ("
        "id INTEGER PRIMARY KEY, account_id INTEGER NOT NULL, folder_id INTEGER NOT NULL,"
        "folder_title TEXT NOT NULL, directory TEXT NOT NULL, interval_minutes INTEGER NOT NULL,"
        "enabled INTEGER NOT NULL DEFAULT 1, next_run INTEGER NOT NULL DEFAULT 0,"
        "status TEXT NOT NULL DEFAULT '等待检查', UNIQUE(account_id, folder_id, directory));"
        "CREATE TABLE IF NOT EXISTS backup_completed ("
        "rule_id INTEGER NOT NULL REFERENCES backup_rules(id) ON DELETE CASCADE,"
        "bvid TEXT NOT NULL, cid INTEGER NOT NULL, path TEXT NOT NULL,"
        "PRIMARY KEY(rule_id,bvid,cid));"
        "CREATE TABLE IF NOT EXISTS favorite_files ("
        "account_id INTEGER NOT NULL, folder_id INTEGER NOT NULL, bvid TEXT NOT NULL, cid INTEGER NOT NULL,"
        "path TEXT NOT NULL, PRIMARY KEY(account_id,folder_id,bvid,cid));"
        "CREATE TABLE IF NOT EXISTS keyword_rules ("
        "id INTEGER PRIMARY KEY, keyword TEXT NOT NULL, since_unix INTEGER NOT NULL, directory TEXT NOT NULL,"
        "interval_minutes INTEGER NOT NULL, enabled INTEGER NOT NULL DEFAULT 1, next_run INTEGER NOT NULL DEFAULT 0,"
        "status TEXT NOT NULL DEFAULT '等待检查', UNIQUE(keyword,since_unix,directory));"
        "CREATE TABLE IF NOT EXISTS keyword_completed ("
        "rule_id INTEGER NOT NULL REFERENCES keyword_rules(id) ON DELETE CASCADE,"
        "bvid TEXT NOT NULL, cid INTEGER NOT NULL, path TEXT NOT NULL, PRIMARY KEY(rule_id,bvid,cid));"
    );

    const auto& sql = GetSqliteApi();
    std::set<std::string> cols;
    {
        StmtHandle stmt(db.db, "PRAGMA table_info(keyword_rules)");
        while (sql.step(stmt.stmt) == SQLITE_ROW) {
            cols.insert(ToLowerAscii(ColText(stmt.stmt, 1)));
        }
    }
    static const std::pair<const char*, const char*> migrations[] = {
        {"interval_seconds", "INTEGER NOT NULL DEFAULT 0"},
        {"keywords_json", "TEXT"},
        {"match_mode", "TEXT NOT NULL DEFAULT 'any'"},
        {"query_delay_ms", "INTEGER NOT NULL DEFAULT 250"},
    };
    ExecSql(db.db, "BEGIN;");
    try {
        for (const auto& [name, def] : migrations) {
            if (!cols.contains(name)) {
                std::string alter = std::string("ALTER TABLE keyword_rules ADD COLUMN ") + name + " " + def;
                ExecSql(db.db, alter.c_str());
            }
        }
        ExecSql(db.db, "COMMIT;");
    } catch (...) {
        sql.exec(db.db, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }
}

std::vector<BackupRule> BackupStore::List() {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT id,account_id,folder_id,folder_title,directory,interval_minutes,enabled,next_run,status FROM backup_rules ORDER BY id");
    std::vector<BackupRule> out;
    while (sql.step(stmt.stmt) == SQLITE_ROW) {
        BackupRule r;
        r.id = sql.column_int64(stmt.stmt, 0);
        r.accountId = sql.column_int64(stmt.stmt, 1);
        r.folderId = sql.column_int64(stmt.stmt, 2);
        r.folderTitle = ColText(stmt.stmt, 3);
        r.directory = ColText(stmt.stmt, 4);
        r.intervalMinutes = static_cast<int>(sql.column_int64(stmt.stmt, 5));
        r.enabled = sql.column_int64(stmt.stmt, 6) != 0;
        r.nextRun = sql.column_int64(stmt.stmt, 7);
        r.status = ColText(stmt.stmt, 8);
        out.push_back(std::move(r));
    }
    return out;
}

void BackupStore::Add(int64_t accountId, const FavoriteFolder& folder, const std::string& directory, int minutes) {
    if (accountId <= 0 || folder.id <= 0 || minutes < 5 || minutes > 10080 || !std::filesystem::exists(PathFromUtf8(directory))) {
        throw std::invalid_argument("账号、目录或检查间隔无效。");
    }
    auto path = NormalizeDirPath(directory);
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "INSERT INTO backup_rules(account_id,folder_id,folder_title,directory,interval_minutes) VALUES(?,?,?,?,?)");
    sql.bind_int64(stmt.stmt, 1, accountId);
    sql.bind_int64(stmt.stmt, 2, folder.id);
    sql.bind_text(stmt.stmt, 3, folder.title.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_text(stmt.stmt, 4, path.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 5, minutes);
    if (sql.step(stmt.stmt) != SQLITE_DONE) {
        throw std::runtime_error(sql.errmsg(db.db));
    }
}

int BackupStore::AddMany(int64_t accountId, const std::vector<FavoriteFolder>& folders, const std::string& directory, int minutes) {
    if (accountId <= 0 || folders.empty() || minutes < 5 || minutes > 10080 || !std::filesystem::exists(PathFromUtf8(directory))) {
        throw std::invalid_argument("账号、目录或检查间隔无效。");
    }
    for (const auto& f : folders) {
        if (f.id <= 0) throw std::invalid_argument("账号、目录或检查间隔无效。");
    }
    auto path = NormalizeDirPath(directory);
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    ExecSql(db.db, "BEGIN;");
    int added = 0;
    try {
        StmtHandle stmt(db.db, "INSERT OR IGNORE INTO backup_rules(account_id,folder_id,folder_title,directory,interval_minutes) VALUES(?,?,?,?,?)");
        std::set<int64_t> seen;
        for (const auto& f : folders) {
            if (!seen.insert(f.id).second) continue;
            sql.reset(stmt.stmt);
            sql.clear_bindings(stmt.stmt);
            sql.bind_int64(stmt.stmt, 1, accountId);
            sql.bind_int64(stmt.stmt, 2, f.id);
            sql.bind_text(stmt.stmt, 3, f.title.c_str(), -1, BILI_SQLITE_TRANSIENT);
            sql.bind_text(stmt.stmt, 4, path.c_str(), -1, BILI_SQLITE_TRANSIENT);
            sql.bind_int64(stmt.stmt, 5, minutes);
            if (sql.step(stmt.stmt) != SQLITE_DONE) throw std::runtime_error(sql.errmsg(db.db));
            added += sql.changes(db.db);
        }
        ExecSql(db.db, "COMMIT;");
    } catch (...) {
        sql.exec(db.db, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }
    return added;
}

void BackupStore::SetEnabled(int64_t id, bool enabled) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "UPDATE backup_rules SET enabled=?,next_run=CASE WHEN ?=1 THEN 0 ELSE next_run END,status=CASE WHEN ?=1 THEN '等待检查' ELSE '已暂停' END WHERE id=?");
    int v = enabled ? 1 : 0;
    sql.bind_int64(stmt.stmt, 1, v);
    sql.bind_int64(stmt.stmt, 2, v);
    sql.bind_int64(stmt.stmt, 3, v);
    sql.bind_int64(stmt.stmt, 4, id);
    sql.step(stmt.stmt);
}

void BackupStore::Remove(int64_t id) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "DELETE FROM backup_rules WHERE id=?");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.step(stmt.stmt);
}

void BackupStore::RunNow(int64_t id) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "UPDATE backup_rules SET next_run=0 WHERE id=? AND enabled=1");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.step(stmt.stmt);
}

bool BackupStore::Enabled(int64_t id) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT enabled FROM backup_rules WHERE id=?");
    sql.bind_int64(stmt.stmt, 1, id);
    return sql.step(stmt.stmt) == SQLITE_ROW && sql.column_int64(stmt.stmt, 0) == 1;
}

void BackupStore::SetStatus(int64_t id, const std::string& status, std::optional<int64_t> nextRun) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "UPDATE backup_rules SET status=?, next_run=COALESCE(?,next_run) WHERE id=? AND enabled=1");
    sql.bind_text(stmt.stmt, 1, status.c_str(), -1, BILI_SQLITE_TRANSIENT);
    if (nextRun) sql.bind_int64(stmt.stmt, 2, *nextRun);
    else sql.bind_null(stmt.stmt, 2);
    sql.bind_int64(stmt.stmt, 3, id);
    sql.step(stmt.stmt);
}

bool BackupStore::IsCompleted(int64_t id, const std::string& bvid, int64_t cid) {
    auto p = CompletedPath(id, bvid, cid);
    return p.has_value() && std::filesystem::exists(PathFromUtf8(*p));
}

std::optional<std::string> BackupStore::CompletedPath(int64_t id, const std::string& bvid, int64_t cid) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT path FROM backup_completed WHERE rule_id=? AND bvid=? AND cid=?");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.bind_text(stmt.stmt, 2, bvid.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 3, cid);
    if (sql.step(stmt.stmt) == SQLITE_ROW && sql.column_type(stmt.stmt, 0) != SQLITE_NULL) {
        return ColText(stmt.stmt, 0);
    }
    return std::nullopt;
}

std::vector<std::string> BackupStore::CompletedPaths(int64_t id) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT DISTINCT path FROM backup_completed WHERE rule_id=?");
    sql.bind_int64(stmt.stmt, 1, id);
    std::vector<std::string> out;
    while (sql.step(stmt.stmt) == SQLITE_ROW) out.push_back(ColText(stmt.stmt, 0));
    return out;
}

void BackupStore::ForgetFavoriteFile(int64_t accountId, int64_t folderId, const std::string& path) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "DELETE FROM favorite_files WHERE account_id=? AND folder_id=? AND path=?");
    sql.bind_int64(stmt.stmt, 1, accountId);
    sql.bind_int64(stmt.stmt, 2, folderId);
    sql.bind_text(stmt.stmt, 3, path.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.step(stmt.stmt);
}

std::optional<std::string> BackupStore::FavoriteFile(int64_t accountId, int64_t folderId, const std::string& bvid, int64_t cid) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT path FROM favorite_files WHERE account_id=? AND folder_id=? AND bvid=? AND cid=?");
    sql.bind_int64(stmt.stmt, 1, accountId);
    sql.bind_int64(stmt.stmt, 2, folderId);
    sql.bind_text(stmt.stmt, 3, bvid.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 4, cid);
    if (sql.step(stmt.stmt) == SQLITE_ROW && sql.column_type(stmt.stmt, 0) != SQLITE_NULL) {
        return ColText(stmt.stmt, 0);
    }
    return std::nullopt;
}

void BackupStore::RecordFavoriteFile(int64_t accountId, int64_t folderId, const std::string& bvid, int64_t cid, const std::string& path) {
    auto full = PathToUtf8(std::filesystem::absolute(PathFromUtf8(path)));
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "INSERT OR REPLACE INTO favorite_files(account_id,folder_id,bvid,cid,path) VALUES(?,?,?,?,?)");
    sql.bind_int64(stmt.stmt, 1, accountId);
    sql.bind_int64(stmt.stmt, 2, folderId);
    sql.bind_text(stmt.stmt, 3, bvid.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 4, cid);
    sql.bind_text(stmt.stmt, 5, full.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.step(stmt.stmt);
}

void BackupStore::MarkCompleted(int64_t id, const std::string& bvid, int64_t cid, const std::string& path) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "INSERT OR REPLACE INTO backup_completed(rule_id,bvid,cid,path) SELECT ?,?,?,? WHERE EXISTS(SELECT 1 FROM backup_rules WHERE id=?)");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.bind_text(stmt.stmt, 2, bvid.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 3, cid);
    sql.bind_text(stmt.stmt, 4, path.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 5, id);
    sql.step(stmt.stmt);
}

std::vector<KeywordRule> BackupStore::ListKeywords() {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT id,keyword,since_unix,directory,interval_minutes,enabled,next_run,status,interval_seconds,keywords_json,match_mode,query_delay_ms FROM keyword_rules ORDER BY id");
    std::vector<KeywordRule> rules;
    while (sql.step(stmt.stmt) == SQLITE_ROW) {
        KeywordRule r;
        r.id = sql.column_int64(stmt.stmt, 0);
        r.keyword = ColText(stmt.stmt, 1);
        r.sinceUnix = sql.column_int64(stmt.stmt, 2);
        r.directory = ColText(stmt.stmt, 3);
        r.intervalMinutes = static_cast<int>(sql.column_int64(stmt.stmt, 4));
        r.enabled = sql.column_int64(stmt.stmt, 5) != 0;
        r.nextRun = sql.column_int64(stmt.stmt, 6);
        r.status = ColText(stmt.stmt, 7);
        r.intervalSeconds = static_cast<int>(sql.column_int64(stmt.stmt, 8));
        if (sql.column_type(stmt.stmt, 9) == SQLITE_NULL) {
            r.terms = {r.keyword};
        } else {
            auto arr = nlohmann::json::parse(ColText(stmt.stmt, 9));
            if (!arr.is_array()) throw std::runtime_error("关键词规则数据无效。");
            for (const auto& item : arr) r.terms.push_back(item.get<std::string>());
        }
        std::string mode = ColText(stmt.stmt, 10);
        if (mode == "any") r.matchMode = KeywordMatchMode::Any;
        else if (mode == "all") r.matchMode = KeywordMatchMode::All;
        else throw std::runtime_error("关键词规则匹配方式无效。");
        r.queryDelayMs = static_cast<int>(sql.column_int64(stmt.stmt, 11));
        if (r.terms.empty() || r.terms.size() > 20 || r.intervalSeconds < 0 || r.intervalSeconds > 604800 ||
            (r.intervalSeconds > 0 && r.intervalSeconds < 30) || r.intervalMinutes < 1 || r.intervalMinutes > 10080 ||
            (r.queryDelayMs != 250 && r.queryDelayMs != 1500)) {
            throw std::runtime_error("关键词规则间隔无效。");
        }
        rules.push_back(std::move(r));
    }
    return rules;
}

void BackupStore::AddKeyword(const std::vector<std::string>& keywords, int64_t sinceUnix, const std::string& directory, int seconds, KeywordMatchMode mode, int queryDelayMs) {
    if (keywords.empty() || keywords.size() > 20 || sinceUnix <= 0 || seconds < 30 || seconds > 604800 ||
        (queryDelayMs != 250 && queryDelayMs != 1500) || !std::filesystem::exists(PathFromUtf8(directory))) {
        throw std::invalid_argument("关键词、起始时间、目录或检查间隔无效。");
    }
    std::vector<std::string> terms;
    std::set<std::string> dedup;
    for (const auto& raw : keywords) {
        auto t = Trim(raw);
        if (t.empty() || t.size() > 200 || HasControlChar(t) || !dedup.insert(ToUpperAscii(t)).second) {
            throw std::invalid_argument("请输入不重复的关键词，每项最多 200 个字符。");
        }
        terms.push_back(std::move(t));
    }
    std::string termsJson = nlohmann::json(terms).dump();
    std::string key;
    if (terms.size() == 1) {
        key = terms[0];
    } else {
        std::vector<std::string> sorted(dedup.begin(), dedup.end());
        key = std::string("组合:") + (mode == KeywordMatchMode::All ? "All:" : "Any:") + nlohmann::json(sorted).dump();
    }
    auto path = NormalizeDirPath(directory);
    int minutes = std::max(1, (seconds + 59) / 60);

    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "INSERT INTO keyword_rules(keyword,since_unix,directory,interval_minutes,interval_seconds,keywords_json,match_mode,query_delay_ms) VALUES(?,?,?,?,?,?,?,?)");
    sql.bind_text(stmt.stmt, 1, key.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 2, sinceUnix);
    sql.bind_text(stmt.stmt, 3, path.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 4, minutes);
    sql.bind_int64(stmt.stmt, 5, seconds);
    sql.bind_text(stmt.stmt, 6, termsJson.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_text(stmt.stmt, 7, mode == KeywordMatchMode::All ? "all" : "any", -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 8, queryDelayMs);
    if (sql.step(stmt.stmt) != SQLITE_DONE) throw std::runtime_error(sql.errmsg(db.db));
}

void BackupStore::SetKeywordEnabled(int64_t id, bool enabled) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "UPDATE keyword_rules SET enabled=?,next_run=CASE WHEN ?=1 THEN 0 ELSE next_run END,status=CASE WHEN ?=1 THEN '等待检查' ELSE '已暂停' END WHERE id=?");
    int v = enabled ? 1 : 0;
    sql.bind_int64(stmt.stmt, 1, v);
    sql.bind_int64(stmt.stmt, 2, v);
    sql.bind_int64(stmt.stmt, 3, v);
    sql.bind_int64(stmt.stmt, 4, id);
    sql.step(stmt.stmt);
}

void BackupStore::RemoveKeyword(int64_t id) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "DELETE FROM keyword_rules WHERE id=?");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.step(stmt.stmt);
}

void BackupStore::RunKeywordNow(int64_t id) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "UPDATE keyword_rules SET next_run=0 WHERE id=? AND enabled=1");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.step(stmt.stmt);
}

bool BackupStore::KeywordEnabled(int64_t id) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT enabled FROM keyword_rules WHERE id=?");
    sql.bind_int64(stmt.stmt, 1, id);
    return sql.step(stmt.stmt) == SQLITE_ROW && sql.column_int64(stmt.stmt, 0) == 1;
}

void BackupStore::SetKeywordStatus(int64_t id, const std::string& status, std::optional<int64_t> nextRun) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "UPDATE keyword_rules SET status=?,next_run=COALESCE(?,next_run) WHERE id=? AND enabled=1");
    sql.bind_text(stmt.stmt, 1, status.c_str(), -1, BILI_SQLITE_TRANSIENT);
    if (nextRun) sql.bind_int64(stmt.stmt, 2, *nextRun);
    else sql.bind_null(stmt.stmt, 2);
    sql.bind_int64(stmt.stmt, 3, id);
    sql.step(stmt.stmt);
}

bool BackupStore::KeywordCompleted(int64_t id, const std::string& bvid, int64_t cid) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT path FROM keyword_completed WHERE rule_id=? AND bvid=? AND cid=?");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.bind_text(stmt.stmt, 2, bvid.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 3, cid);
    if (sql.step(stmt.stmt) == SQLITE_ROW && sql.column_type(stmt.stmt, 0) != SQLITE_NULL) {
        return std::filesystem::exists(PathFromUtf8(ColText(stmt.stmt, 0)));
    }
    return false;
}

bool BackupStore::KeywordHasAnyCompleted(int64_t id, const std::string& bvid) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "SELECT 1 FROM keyword_completed WHERE rule_id=? AND bvid=? LIMIT 1");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.bind_text(stmt.stmt, 2, bvid.c_str(), -1, BILI_SQLITE_TRANSIENT);
    return sql.step(stmt.stmt) == SQLITE_ROW;
}

void BackupStore::MarkKeywordCompleted(int64_t id, const std::string& bvid, int64_t cid, const std::string& path) {
    std::lock_guard lock(mutex_);
    DbHandle db(dbPathUtf8_);
    const auto& sql = GetSqliteApi();
    StmtHandle stmt(db.db, "INSERT OR REPLACE INTO keyword_completed(rule_id,bvid,cid,path) SELECT ?,?,?,? WHERE EXISTS(SELECT 1 FROM keyword_rules WHERE id=?)");
    sql.bind_int64(stmt.stmt, 1, id);
    sql.bind_text(stmt.stmt, 2, bvid.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 3, cid);
    sql.bind_text(stmt.stmt, 4, path.c_str(), -1, BILI_SQLITE_TRANSIENT);
    sql.bind_int64(stmt.stmt, 5, id);
    sql.step(stmt.stmt);
}

} // namespace bili
