#pragma once

#include "core/bili_api.hpp"
#include "ui/app_context.hpp"
#include "ui/dpi_theme.hpp"
#include <windows.h>
#include <commctrl.h>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace bili::ui {

class SearchTab {
public:
    explicit SearchTab(AppContext& ctx);
    ~SearchTab();

    HWND Create(HWND parent);
    HWND Hwnd() const { return hwnd_; }
    void RefreshLabels();
    void UpdateFont(const UiFonts& fonts);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout();
    void RunSearch(int page);
    void LoadDetailsForSelection();
    void OpenSelectedVideo();
    void ClearImages();

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    UiFonts fonts_;
    UINT dpi_ = 96;

    HWND editKeyword_ = nullptr;
    HWND cbOrder_ = nullptr;
    HWND btnSearch_ = nullptr;
    HWND lvResults_ = nullptr;
    HIMAGELIST imgList_ = nullptr;

    HWND grpDetails_ = nullptr;
    HWND lblDetailTitle_ = nullptr;
    HWND linkAuthor_ = nullptr;
    HWND lblDetailMeta_ = nullptr;
    HWND lblDetailStats_ = nullptr;
    HWND editDetailDesc_ = nullptr;
    HWND lblDetailState_ = nullptr;

    HWND btnPrev_ = nullptr;
    HWND btnNext_ = nullptr;
    HWND lblPage_ = nullptr;
    HWND btnOpen_ = nullptr;
    HWND lblState_ = nullptr;

    std::string lastKeyword_;
    int currentPage_ = 1;
    int pageCount_ = 0;
    std::vector<SearchVideo> items_;
    std::optional<int64_t> detailAuthorId_;
    std::string detailAuthorName_;

    std::atomic<int> searchGen_{0};
    std::atomic<int> detailGen_{0};
    std::shared_ptr<std::atomic<bool>> coverCancel_;
    std::shared_ptr<std::atomic<bool>> detailCancel_;
};

} // namespace bili::ui
