#pragma once

#include <cstdint>

namespace bili {

struct sqlite3;
struct sqlite3_stmt;

constexpr int SQLITE_OK = 0;
constexpr int SQLITE_ROW = 100;
constexpr int SQLITE_DONE = 101;
constexpr int SQLITE_NULL = 5;
constexpr int SQLITE_OPEN_READWRITE = 0x00000002;
constexpr int SQLITE_OPEN_CREATE = 0x00000004;
using sqlite3_destructor_type = void (*)(void*);
#define BILI_SQLITE_TRANSIENT ((::bili::sqlite3_destructor_type)-1)

struct SqliteApi {
    int (*open_v2)(const char* filename, sqlite3** ppDb, int flags, const char* zVfs) = nullptr;
    int (*close)(sqlite3*) = nullptr;
    int (*exec)(sqlite3*, const char* sql, int (*callback)(void*, int, char**, char**), void*, char** errmsg) = nullptr;
    void (*free)(void*) = nullptr;
    int (*prepare_v2)(sqlite3* db, const char* zSql, int nByte, sqlite3_stmt** ppStmt, const char** pzTail) = nullptr;
    int (*step)(sqlite3_stmt*) = nullptr;
    int (*finalize)(sqlite3_stmt*) = nullptr;
    int (*reset)(sqlite3_stmt*) = nullptr;
    int (*clear_bindings)(sqlite3_stmt*) = nullptr;
    int (*bind_int64)(sqlite3_stmt*, int, int64_t) = nullptr;
    int (*bind_text)(sqlite3_stmt*, int, const char*, int, sqlite3_destructor_type) = nullptr;
    int (*bind_null)(sqlite3_stmt*, int) = nullptr;
    int64_t (*column_int64)(sqlite3_stmt*, int iCol) = nullptr;
    const unsigned char* (*column_text)(sqlite3_stmt*, int iCol) = nullptr;
    int (*column_type)(sqlite3_stmt*, int iCol) = nullptr;
    int (*changes)(sqlite3*) = nullptr;
    const char* (*errmsg)(sqlite3*) = nullptr;
    int (*busy_timeout)(sqlite3*, int ms) = nullptr;
};

const SqliteApi& GetSqliteApi();

} // namespace bili
