#include "core/sqlite_loader.hpp"

#include <windows.h>
#include <mutex>
#include <stdexcept>

namespace bili {

const SqliteApi& GetSqliteApi() {
    static SqliteApi api{};
    static std::once_flag once;
    std::call_once(once, [] {
        HMODULE mod = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) mod = LoadLibraryW(L"winsqlite3.dll");
        if (!mod) throw std::runtime_error("Unable to load winsqlite3.dll from System32");

        auto load = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(mod, name));
            if (!fn) throw std::runtime_error(std::string("Missing winsqlite3 export: ") + name);
        };
        load(api.open_v2, "sqlite3_open_v2");
        load(api.close, "sqlite3_close");
        load(api.exec, "sqlite3_exec");
        load(api.free, "sqlite3_free");
        load(api.prepare_v2, "sqlite3_prepare_v2");
        load(api.step, "sqlite3_step");
        load(api.finalize, "sqlite3_finalize");
        load(api.reset, "sqlite3_reset");
        load(api.clear_bindings, "sqlite3_clear_bindings");
        load(api.bind_int64, "sqlite3_bind_int64");
        load(api.bind_text, "sqlite3_bind_text");
        load(api.bind_null, "sqlite3_bind_null");
        load(api.column_int64, "sqlite3_column_int64");
        load(api.column_text, "sqlite3_column_text");
        load(api.column_type, "sqlite3_column_type");
        load(api.changes, "sqlite3_changes");
        load(api.errmsg, "sqlite3_errmsg");
        load(api.busy_timeout, "sqlite3_busy_timeout");
    });
    return api;
}

} // namespace bili
