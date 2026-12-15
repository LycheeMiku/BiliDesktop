#pragma once

#include "core/download_queue.hpp"
#include "ui/app_context.hpp"
#include "ui/dpi_theme.hpp"
#include <windows.h>
#include <uxtheme.h>
#include <vector>

namespace bili::ui {

class DownloadQueueWindow {
public:
    explicit DownloadQueueWindow(AppContext& ctx);
    ~DownloadQueueWindow();

    void ShowOrActivate(HWND owner);
    HWND Hwnd() const { return hwnd_; }
    void RefreshLabels();
    void RefreshList();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout();
    std::vector<int64_t> TargetEntryIds() const;
    void PerformPause();
    void PerformResume();
    void PerformRetry();
    void PerformCancel();
    void PerformOpen();
    void PerformOpenFolder();
    void PerformRemove();
    void PerformDelete();

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    UiFonts fonts_;
    UINT dpi_ = 96;
    HTHEME progressTheme_ = nullptr;

    HWND lvTasks_ = nullptr;
    HWND btnPause_ = nullptr;
    HWND btnResume_ = nullptr;
    HWND btnRetry_ = nullptr;
    HWND btnCancel_ = nullptr;
    HWND btnOpen_ = nullptr;
    HWND btnFolder_ = nullptr;
    HWND btnRemove_ = nullptr;
    HWND btnDelete_ = nullptr;
    HWND lblStatus_ = nullptr;

    std::vector<DownloadEntrySnapshot> snapshots_;
    int queueListenerId_ = 0;
    int langListenerId_ = 0;
    std::atomic<bool> refreshPosted_{false};
    int64_t lastRefreshMs_ = 0;
    bool suppressCheckSync_ = false;
};

} // namespace bili::ui
