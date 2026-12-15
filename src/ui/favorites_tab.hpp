#pragma once

#include "core/backup_store.hpp"
#include "core/bili_api.hpp"
#include "ui/app_context.hpp"
#include "ui/batch_view.hpp"
#include "ui/dpi_theme.hpp"
#include <windows.h>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace bili::ui {

class FavoritesTab {
public:
    explicit FavoritesTab(AppContext& ctx);
    ~FavoritesTab();

    HWND Create(HWND parent);
    HWND Hwnd() const { return hwnd_; }
    void RefreshRules();
    void RefreshLabels();
    void UpdateFont(const UiFonts& fonts);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout();
    void ShowBatchMode(bool show, const std::string& title = "");
    void LoadFolders();
    void FetchFolderContents();
    void CancelFetch();
    void AddSelectedRule();
    void AddAllRules();
    void RunSelectedRules();
    void ToggleSelectedRules();
    void RemoveSelectedRules();
    std::vector<BackupRule> SelectedOrCheckedRules() const;
    int SelectedIntervalMinutes() const;

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    UiFonts fonts_;
    UINT dpi_ = 96;

    HWND cbFolderKind_ = nullptr;
    HWND cbFolders_ = nullptr;
    HWND btnLoadFolders_ = nullptr;
    HWND btnFetch_ = nullptr;
    HWND btnCancelFetch_ = nullptr;

    HWND grpBackup_ = nullptr;
    HWND editDir_ = nullptr;
    HWND btnBrowse_ = nullptr;
    HWND lblInterval_ = nullptr;
    HWND cbInterval_ = nullptr;
    HWND btnAddSelected_ = nullptr;
    HWND btnAddAll_ = nullptr;
    HWND lvRules_ = nullptr;
    HWND btnRun_ = nullptr;
    HWND btnToggle_ = nullptr;
    HWND btnRemove_ = nullptr;

    HWND btnBack_ = nullptr;
    HWND lblBatchTitle_ = nullptr;
    std::unique_ptr<BatchView> batchView_;
    bool inBatchMode_ = false;

    HWND lblStatus_ = nullptr;

    std::vector<FavoriteFolder> folders_;
    std::vector<BackupRule> rules_;
    std::shared_ptr<std::atomic<bool>> fetchCancel_;
    int64_t foldersAccountId_ = 0;
};

} // namespace bili::ui
