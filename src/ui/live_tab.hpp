#pragma once

#include "core/live_engine.hpp"
#include "ui/app_context.hpp"
#include "ui/dpi_theme.hpp"
#include <windows.h>
#include <atomic>
#include <string>
#include <vector>

namespace bili::ui {

class LiveTab {
public:
    explicit LiveTab(AppContext& ctx);
    ~LiveTab();

    HWND Create(HWND parent);
    HWND Hwnd() const { return hwnd_; }
    void RefreshRooms();
    void RefreshLabels();
    void UpdateFont(const UiFonts& fonts);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout();
    void SetupOptionsFromEngine();
    void UpdatePresetPriority();
    void UpdateModeDescription();
    void SaveOptions();
    void SetRoomBusy(bool busy);
    std::vector<std::string> SelectedRoomIds() const;
    void AddRoom();
    void RefreshSelected();
    void StartSelected();
    void StopSelected();
    void ToggleAutoSelected();
    void RemoveSelected();
    void OpenEvents();
    void OpenReplays();

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    UiFonts fonts_;
    UINT dpi_ = 96;

    HWND editDir_ = nullptr;
    HWND btnDir_ = nullptr;
    HWND btnOpenDir_ = nullptr;
    HWND editInput_ = nullptr;
    HWND btnAdd_ = nullptr;
    HWND lvRooms_ = nullptr;

    HWND btnRefresh_ = nullptr;
    HWND btnStart_ = nullptr;
    HWND btnStop_ = nullptr;
    HWND btnAuto_ = nullptr;
    HWND btnRemove_ = nullptr;
    HWND btnEvents_ = nullptr;
    HWND btnReplays_ = nullptr;

    HWND btnToggleSettings_ = nullptr;
    bool settingsExpanded_ = false;
    HWND lblMode_ = nullptr;
    HWND cbMode_ = nullptr;
    HWND lblQuality_ = nullptr;
    HWND cbQuality_ = nullptr;
    HWND lblCodec_ = nullptr;
    HWND cbCodec_ = nullptr;
    HWND lblModeDesc_ = nullptr;
    HWND lblPriority_ = nullptr;
    HWND editPriority_ = nullptr;
    HWND btnSaveOptions_ = nullptr;
    HWND lblCut_ = nullptr;
    HWND cbCut_ = nullptr;
    HWND editCutAmount_ = nullptr;
    HWND cbTitleCut_ = nullptr;
    HWND cbDanmaku_ = nullptr;
    HWND cbCover_ = nullptr;
    HWND lblBackfill_ = nullptr;
    HWND cbBackfill_ = nullptr;
    HWND cbCloudBackfill_ = nullptr;
    HWND lblBackfillHint_ = nullptr;

    HWND lblStatus_ = nullptr;
    HWND lblNotice_ = nullptr;

    std::vector<LiveRoomState> rooms_;
    std::string shownRecorderError_;
    bool roomBusy_ = false;
    std::atomic<int> actionVersion_{0};
};

} // namespace bili::ui
