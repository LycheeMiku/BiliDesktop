#pragma once

#include "ui/app_context.hpp"
#include "ui/batch_view.hpp"
#include "ui/dpi_theme.hpp"
#include <windows.h>
#include <atomic>
#include <memory>
#include <string>

namespace bili::ui {

class UploaderTab {
public:
    explicit UploaderTab(AppContext& ctx);
    ~UploaderTab();

    HWND Create(HWND parent);
    HWND Hwnd() const { return hwnd_; }
    void QueryUploader(const std::string& input);
    void RefreshLabels();
    void UpdateFont(const UiFonts& fonts);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout();
    void StartFetch();
    void CancelFetch();

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    UiFonts fonts_;
    UINT dpi_ = 96;

    HWND lblInput_ = nullptr;
    HWND editInput_ = nullptr;
    HWND btnFetch_ = nullptr;
    HWND btnCancel_ = nullptr;
    HWND lblStatus_ = nullptr;
    std::unique_ptr<BatchView> batchView_;

    std::atomic<int> gen_{0};
    std::shared_ptr<std::atomic<bool>> cancelFlag_;
};

} // namespace bili::ui
