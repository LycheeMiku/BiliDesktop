#pragma once

#include "core/batch_engine.hpp"
#include "ui/app_context.hpp"
#include "ui/audio_options_panel.hpp"
#include "ui/dpi_theme.hpp"
#include <windows.h>
#include <atomic>
#include <optional>
#include <thread>
#include <vector>

namespace bili::ui {

class BatchView {
public:
    explicit BatchView(AppContext& ctx);
    ~BatchView();

    HWND Create(HWND parent);
    HWND Hwnd() const { return hwnd_; }
    void SetJobs(std::vector<BatchJobItem> jobs, std::optional<FavoriteTarget> favTarget = std::nullopt, const std::string& initialDir = "");
    void RefreshLabels();
    void UpdateFont(const UiFonts& fonts);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout();
    void PopulateComboLabels();
    void StartDownload();
    void StopDownload();
    void SyncSelectionFromList();

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    HFONT font_ = nullptr;
    UINT dpi_ = 96;

    HWND editDir_ = nullptr;
    HWND btnBrowse_ = nullptr;
    HWND btnSelectAll_ = nullptr;
    HWND btnSelectNone_ = nullptr;
    HWND lblMode_ = nullptr;
    HWND cbMode_ = nullptr;
    HWND lblFormat_ = nullptr;
    HWND cbFormat_ = nullptr;
    AudioOptionsPanel audioOpts_;
    HWND lvJobs_ = nullptr;
    HWND btnStart_ = nullptr;
    HWND btnStop_ = nullptr;
    HWND btnQueue_ = nullptr;
    HWND lblSummary_ = nullptr;
    HWND lblHint_ = nullptr;

    std::vector<BatchJobItem> jobs_;
    std::optional<FavoriteTarget> favoriteTarget_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::atomic<bool> running_{false};
    std::atomic<bool> stopFlag_{false};
    std::thread worker_;
};

} // namespace bili::ui
