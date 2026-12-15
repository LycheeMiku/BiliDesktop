#include "ui/search_tab.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/listview_helpers.hpp"

#include <thread>

namespace bili::ui {

namespace {
constexpr const wchar_t* kSearchTabClass = L"BiliDesktopSearchTab";
enum {
    IDC_KEYWORD = 2101,
    IDC_ORDER,
    IDC_SEARCH,
    IDC_RESULTS,
    IDC_AUTHOR_LINK,
    IDC_PREV,
    IDC_NEXT,
    IDC_OPEN,
};
} // namespace

SearchTab::SearchTab(AppContext& ctx) : ctx_(ctx) {}

SearchTab::~SearchTab() {
    if (coverCancel_) coverCancel_->store(true);
    if (detailCancel_) detailCancel_->store(true);
    ClearImages();
}

HWND SearchTab::Create(HWND parent) {
    RegisterClassOnce(ctx_.hInstance, kSearchTabClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    hwnd_ = CreateWindowExW(0, kSearchTabClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 700, 460, parent, nullptr, ctx_.hInstance, this);
    return hwnd_;
}

void SearchTab::ClearImages() {
    if (lvResults_) ListView_SetImageList(lvResults_, nullptr, LVSIL_SMALL);
    if (imgList_) { ImageList_Destroy(imgList_); imgList_ = nullptr; }
}

LRESULT CALLBACK SearchTab::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SearchTab* self = reinterpret_cast<SearchTab*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<SearchTab*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT SearchTab::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;
    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            fonts_.CreateForDpi(dpi_);

            editKeyword_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 300, 26, hwnd_, reinterpret_cast<HMENU>(IDC_KEYWORD), ctx_.hInstance, nullptr);
            cbOrder_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 110, 180, hwnd_, reinterpret_cast<HMENU>(IDC_ORDER), ctx_.hInstance, nullptr);
            btnSearch_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 90, 26, hwnd_, reinterpret_cast<HMENU>(IDC_SEARCH), ctx_.hInstance, nullptr);
            EnableEnterSubmit(editKeyword_, [this] { RunSearch(1); });

            lvResults_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL, 0, 0, 400, 300, hwnd_, reinterpret_cast<HMENU>(IDC_RESULTS), ctx_.hInstance, nullptr);
            SetupReportListView(lvResults_, false, false);
            AddListViewColumn(lvResults_, 0, Localizer::Translate("标题"), Scale(280, dpi_));
            AddListViewColumn(lvResults_, 1, "UP", Scale(110, dpi_));
            AddListViewColumn(lvResults_, 2, Localizer::Translate("播放量"), Scale(80, dpi_));

            grpDetails_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 280, 300, hwnd_, nullptr, ctx_.hInstance, nullptr);
            lblDetailTitle_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 250, 44, hwnd_, nullptr, ctx_.hInstance, nullptr);
            linkAuthor_ = CreateWindowExW(0, WC_LINK, L"", WS_CHILD | WS_TABSTOP, 0, 0, 250, 22, hwnd_, reinterpret_cast<HMENU>(IDC_AUTHOR_LINK), ctx_.hInstance, nullptr);
            lblDetailMeta_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 250, 36, hwnd_, nullptr, ctx_.hInstance, nullptr);
            lblDetailStats_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 250, 56, hwnd_, nullptr, ctx_.hInstance, nullptr);
            editDetailDesc_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL, 0, 0, 250, 100, hwnd_, nullptr, ctx_.hInstance, nullptr);
            lblDetailState_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 250, 22, hwnd_, nullptr, ctx_.hInstance, nullptr);

            btnPrev_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, 0, 0, 84, 26, hwnd_, reinterpret_cast<HMENU>(IDC_PREV), ctx_.hInstance, nullptr);
            btnNext_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, 0, 0, 84, 26, hwnd_, reinterpret_cast<HMENU>(IDC_NEXT), ctx_.hInstance, nullptr);
            lblPage_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 120, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            btnOpen_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 110, 26, hwnd_, reinterpret_cast<HMENU>(IDC_OPEN), ctx_.hInstance, nullptr);
            lblState_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 400, 20, hwnd_, nullptr, ctx_.hInstance, nullptr);

            SetFontAllChildren(hwnd_, fonts_.regular);
            SendMessageW(lblDetailTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.bold), TRUE);
            SetupComboDropHeight(cbOrder_);
            EnsureChildrenClipSiblings(hwnd_);
            SetupGroupBox(grpDetails_, true);
            EnableTabPageTheme(hwnd_);
            RefreshLabels();
            return 0;
        }
        case WM_SIZE:
            Layout();
            return 0;
        case WM_ERASEBKGND:
            return PaintTabPageBackground(hwnd_, reinterpret_cast<HDC>(wParam)) ? 1 : 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return HandleTabCtlColor(reinterpret_cast<HDC>(wParam));
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_SEARCH && code == BN_CLICKED) RunSearch(1);
            else if (id == IDC_PREV && code == BN_CLICKED && currentPage_ > 1) RunSearch(currentPage_ - 1);
            else if (id == IDC_NEXT && code == BN_CLICKED && currentPage_ < pageCount_) RunSearch(currentPage_ + 1);
            else if (id == IDC_OPEN && code == BN_CLICKED) OpenSelectedVideo();
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (nm->idFrom == IDC_RESULTS) {
                if (nm->code == LVN_ITEMCHANGED) {
                    auto* lvn = reinterpret_cast<NMLISTVIEW*>(lParam);
                    if ((lvn->uChanged & LVIF_STATE) && (lvn->uNewState & LVIS_SELECTED)) {
                        LoadDetailsForSelection();
                    }
                } else if (nm->code == NM_DBLCLK) {
                    OpenSelectedVideo();
                }
            } else if (nm->idFrom == IDC_AUTHOR_LINK && (nm->code == NM_CLICK || nm->code == NM_RETURN)) {
                if (detailAuthorId_ && *detailAuthorId_ > 0 && ctx_.openUploader) {
                    ctx_.openUploader(*detailAuthorId_, detailAuthorName_);
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void SearchTab::UpdateFont(const UiFonts& fonts) {
    dpi_ = fonts.dpi;
    fonts_.CreateForDpi(dpi_);
    SetFontAllChildren(hwnd_, fonts_.regular);
    SendMessageW(lblDetailTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.bold), TRUE);
    Layout();
}

void SearchTab::RefreshLabels() {
    SetTextUtf8(btnSearch_, Localizer::Translate("搜索"));
    SetTextUtf8(grpDetails_, Localizer::Translate("视频详情"));
    SetTextUtf8(btnPrev_, Localizer::Translate("上一页"));
    SetTextUtf8(btnNext_, Localizer::Translate("下一页"));
    SetTextUtf8(btnOpen_, Localizer::Translate("解析选中视频"));
    SetListViewColumnText(lvResults_, 0, Localizer::Translate("标题"));
    SetListViewColumnText(lvResults_, 1, "UP");
    SetListViewColumnText(lvResults_, 2, Localizer::Translate("播放量"));

    int sel = std::max(0, static_cast<int>(SendMessageW(cbOrder_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbOrder_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"综合排序", "最新发布", "最多播放", "最多收藏"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbOrder_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbOrder_, CB_SETCURSEL, sel, 0);
    Layout();
}

void SearchTab::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int gap = Scale(8, dpi_);
    int rowH = Scale(26, dpi_);

    int searchW = Scale(86, dpi_);
    int orderW = Scale(115, dpi_);
    MoveWindow(editKeyword_, 0, 0, std::max(80, w - searchW - orderW - gap * 2), rowH, TRUE);
    MoveWindow(cbOrder_, w - searchW - orderW - gap, 0, orderW, rowH, TRUE);
    MoveWindow(btnSearch_, w - searchW, 0, searchW, rowH, TRUE);

    int topY = rowH + gap;
    int bottomH = rowH + gap + Scale(20, dpi_);
    int midH = std::max(Scale(160, dpi_), h - topY - bottomH - gap);
    int detailW = std::clamp(Scale(290, dpi_), Scale(220, dpi_), std::max(Scale(220, dpi_), w / 3));
    int listW = std::max(Scale(200, dpi_), w - detailW - Scale(12, dpi_));

    MoveWindow(lvResults_, 0, topY, listW, midH, TRUE);
    int col2 = Scale(82, dpi_);
    int col1 = Scale(110, dpi_);
    ListView_SetColumnWidth(lvResults_, 0, std::max(Scale(120, dpi_), listW - col1 - col2 - Scale(24, dpi_)));
    ListView_SetColumnWidth(lvResults_, 1, col1);
    ListView_SetColumnWidth(lvResults_, 2, col2);

    int dx = listW + Scale(12, dpi_);
    SetWindowPos(grpDetails_, HWND_BOTTOM, dx, topY, detailW, midH, SWP_NOACTIVATE);
    int pad = Scale(10, dpi_);
    int innerW = std::max(60, detailW - pad * 2);
    int dy = topY + Scale(22, dpi_);
    MoveWindow(lblDetailTitle_, dx + pad, dy, innerW, Scale(40, dpi_), TRUE); dy += Scale(44, dpi_);
    MoveWindow(linkAuthor_, dx + pad, dy, innerW, Scale(22, dpi_), TRUE); dy += Scale(24, dpi_);
    MoveWindow(lblDetailMeta_, dx + pad, dy, innerW, Scale(34, dpi_), TRUE); dy += Scale(38, dpi_);
    MoveWindow(lblDetailStats_, dx + pad, dy, innerW, Scale(54, dpi_), TRUE); dy += Scale(58, dpi_);
    int descH = std::max(Scale(40, dpi_), topY + midH - dy - Scale(30, dpi_));
    MoveWindow(editDetailDesc_, dx + pad, dy, innerW, descH, TRUE); dy += descH + Scale(4, dpi_);
    MoveWindow(lblDetailState_, dx + pad, dy, innerW, Scale(20, dpi_), TRUE);

    int py = topY + midH + gap;
    int prevW = MeasureButtonWidth(btnPrev_, dpi_, 78);
    int nextW = MeasureButtonWidth(btnNext_, dpi_, 78);
    int openW = MeasureButtonWidth(btnOpen_, dpi_, 110);
    MoveWindow(btnPrev_, 0, py, prevW, rowH, TRUE);
    MoveWindow(btnNext_, prevW + gap, py, nextW, rowH, TRUE);
    MoveWindow(lblPage_, prevW + nextW + gap * 2, py, std::max(60, w - prevW - nextW - openW - gap * 3), rowH, TRUE);
    MoveWindow(btnOpen_, w - openW, py, openW, rowH, TRUE);

    MoveWindow(lblState_, 0, py + rowH + Scale(4, dpi_), w, Scale(20, dpi_), TRUE);
}

void SearchTab::RunSearch(int page) {
    std::string kw = Trim(GetTextUtf8(editKeyword_));
    if (kw.empty()) return;
    lastKeyword_ = kw;
    int ordIdx = std::max(0, static_cast<int>(SendMessageW(cbOrder_, CB_GETCURSEL, 0, 0)));
    static const char* orders[] = {"totalrank", "pubdate", "click", "stow"};
    std::string order = orders[std::min(ordIdx, 3)];

    if (coverCancel_) coverCancel_->store(true);
    coverCancel_ = std::make_shared<std::atomic<bool>>(false);
    int gen = ++searchGen_;
    auto cancel = coverCancel_;

    SetTextUtf8(lblState_, Localizer::Dynamic("正在搜索第 " + std::to_string(page) + " 页…"));
    EnableWindow(btnSearch_, FALSE);

    std::thread([this, kw, page, order, gen, cancel] {
        try {
            auto res = ctx_.api.SearchVideos(kw, page, order, cancel.get());
            PostUiTask(hwnd_, [this, res = std::move(res), gen, cancel]() mutable {
                EnableWindow(btnSearch_, TRUE);
                if (searchGen_.load() != gen) return;
                currentPage_ = res.page;
                pageCount_ = res.pageCount;
                items_ = std::move(res.items);

                ClearImages();
                int thumbW = Scale(96, dpi_);
                int thumbH = Scale(54, dpi_);
                imgList_ = ImageList_Create(thumbW, thumbH, ILC_COLOR32, static_cast<int>(items_.size()) + 1, 4);
                // Index 0: placeholder light gray bitmap
                BITMAPINFO phBmi{};
                phBmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                phBmi.bmiHeader.biWidth = thumbW;
                phBmi.bmiHeader.biHeight = -thumbH;
                phBmi.bmiHeader.biPlanes = 1;
                phBmi.bmiHeader.biBitCount = 32;
                phBmi.bmiHeader.biCompression = BI_RGB;
                void* phBits = nullptr;
                HBITMAP ph = CreateDIBSection(nullptr, &phBmi, DIB_RGB_COLORS, &phBits, nullptr, 0);
                if (ph && phBits) {
                    auto* px = static_cast<uint32_t*>(phBits);
                    std::fill(px, px + thumbW * thumbH, 0xFFE6E6E6u);
                    ImageList_Add(imgList_, ph, nullptr);
                    DeleteObject(ph);
                }
                ListView_SetImageList(lvResults_, imgList_, LVSIL_SMALL);

                auto fmtDuration = [](const std::string& raw) -> std::string {
                    auto parts = Split(raw, ':', false);
                    if (parts.size() == 2 && parts[1].size() == 1) return parts[0] + ":0" + parts[1];
                    return raw;
                };

                ListView_DeleteAllItems(lvResults_);
                for (size_t i = 0; i < items_.size(); ++i) {
                    const auto& it = items_[i];
                    std::wstring wTitle = ToWide(it.title + " (" + fmtDuration(it.duration) + ")");
                    LVITEMW lvi{};
                    lvi.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM;
                    lvi.iItem = static_cast<int>(i);
                    lvi.pszText = wTitle.data();
                    lvi.iImage = 0;
                    lvi.lParam = static_cast<LPARAM>(i);
                    int idx = ListView_InsertItem(lvResults_, &lvi);
                    if (idx >= 0) {
                        auto wAuth = ToWide(it.author);
                        auto wViews = ToWide(it.views ? std::to_string(*it.views) : "—");
                        ListView_SetItemText(lvResults_, idx, 1, wAuth.data());
                        ListView_SetItemText(lvResults_, idx, 2, wViews.data());
                    }
                }

                EnableWindow(btnPrev_, currentPage_ > 1 ? TRUE : FALSE);
                EnableWindow(btnNext_, currentPage_ < pageCount_ ? TRUE : FALSE);
                SetTextUtf8(lblPage_, Localizer::Format("第 {0} / {1} 页", {std::to_string(currentPage_), std::to_string(std::max(1, pageCount_))}));
                SetTextUtf8(lblState_, Localizer::Format("本页 {0} 条", {std::to_string(items_.size())}));

                // Fetch thumbnails asynchronously
                auto itemsCopy = items_;
                std::thread([this, itemsCopy = std::move(itemsCopy), thumbW, thumbH, gen, cancel] {
                    for (size_t i = 0; i < itemsCopy.size(); ++i) {
                        if (cancel->load() || searchGen_.load() != gen) return;
                        std::string coverUrl = itemsCopy[i].coverUrl;
                        if (coverUrl.empty()) continue;
                        try {
                            auto bytes = ctx_.api.GetCoverPreview(coverUrl, cancel.get());
                            if (cancel->load() || searchGen_.load() != gen) return;
                            HBITMAP bmp = DecodeImageToBitmap(bytes, thumbW, thumbH);
                            if (!bmp && coverUrl.find('@') == std::string::npos && coverUrl.find('?') == std::string::npos) {
                                auto jpgBytes = ctx_.api.GetCoverPreview(coverUrl + "@240w_135h_1c.jpg", cancel.get());
                                if (cancel->load() || searchGen_.load() != gen) return;
                                bmp = DecodeImageToBitmap(jpgBytes, thumbW, thumbH);
                            }
                            if (bmp) {
                                PostUiTask(hwnd_, [this, i, bmp, gen] {
                                    if (searchGen_.load() != gen || !imgList_) { DeleteObject(bmp); return; }
                                    int imgIdx = ImageList_Add(imgList_, bmp, nullptr);
                                    DeleteObject(bmp);
                                    if (imgIdx >= 0 && static_cast<int>(i) < ListView_GetItemCount(lvResults_)) {
                                        LVITEMW lvi{};
                                        lvi.mask = LVIF_IMAGE;
                                        lvi.iItem = static_cast<int>(i);
                                        lvi.iImage = imgIdx;
                                        ListView_SetItem(lvResults_, &lvi);
                                        ListView_RedrawItems(lvResults_, static_cast<int>(i), static_cast<int>(i));
                                    }
                                });
                            }
                        } catch (...) {}
                    }
                }).detach();
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err, gen] {
                EnableWindow(btnSearch_, TRUE);
                if (searchGen_.load() != gen) return;
                SetTextUtf8(lblState_, Localizer::Dynamic("搜索失败：" + err));
            });
        }
    }).detach();
}

void SearchTab::LoadDetailsForSelection() {
    int sel = GetSelectedIndex(lvResults_);
    if (sel < 0 || sel >= static_cast<int>(items_.size())) return;
    const auto& item = items_[sel];
    if (detailCancel_) detailCancel_->store(true);
    detailCancel_ = std::make_shared<std::atomic<bool>>(false);
    int gen = ++detailGen_;
    auto cancel = detailCancel_;

    SetTextUtf8(lblDetailTitle_, item.title);
    detailAuthorId_ = item.authorId;
    detailAuthorName_ = item.author;
    if (item.authorId && *item.authorId > 0) {
        SetTextUtf8(linkAuthor_, "<a>" + item.author + "</a>");
        ShowWindow(linkAuthor_, SW_SHOW);
    } else {
        ShowWindow(linkAuthor_, SW_HIDE);
    }
    SetTextUtf8(lblDetailMeta_, item.bvid + " · " + item.duration);
    SetTextUtf8(lblDetailStats_, "");
    SetTextUtf8(editDetailDesc_, item.description);
    SetTextUtf8(lblDetailState_, Localizer::Translate("正在读取详情…"));

    std::string bvid = item.bvid;
    std::thread([this, bvid, gen, cancel] {
        try {
            auto d = ctx_.api.GetSearchVideoDetails(bvid, cancel.get());
            if (cancel->load() || detailGen_.load() != gen) return;
            PostUiTask(hwnd_, [this, d = std::move(d), gen] {
                if (detailGen_.load() != gen) return;
                SetTextUtf8(lblDetailTitle_, d.title);
                detailAuthorId_ = d.authorId;
                detailAuthorName_ = d.author;
                if (d.authorId && *d.authorId > 0) {
                    SetTextUtf8(linkAuthor_, "<a>" + d.author + "</a>");
                    ShowWindow(linkAuthor_, SW_SHOW);
                }
                std::string meta = d.bvid;
                if (!d.category.empty()) meta += " · " + d.category;
                if (d.publishUnix) meta += "\n" + Localizer::Translate("发布时间") + ": " + FormatLocalTime(*d.publishUnix);
                SetTextUtf8(lblDetailMeta_, meta);

                auto fmtOpt = [](const std::string& label, std::optional<int64_t> v) {
                    return Localizer::Translate(label) + ": " + (v ? std::to_string(*v) : "—");
                };
                std::string stats = fmtOpt("播放量", d.views) + "   " + fmtOpt("点赞", d.likes) + "\n" +
                                    fmtOpt("投币", d.coins) + "   " + fmtOpt("收藏数", d.favorites) + "\n" +
                                    fmtOpt("评论数", d.replies) + "   " + fmtOpt("弹幕数", d.danmaku);
                SetTextUtf8(lblDetailStats_, stats);
                SetTextUtf8(editDetailDesc_, ReplaceAll(d.description, "\n", "\r\n"));
                SetTextUtf8(lblDetailState_, "");
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err, gen] {
                if (detailGen_.load() != gen) return;
                SetTextUtf8(lblDetailState_, Localizer::Dynamic("详情读取失败：" + err));
            });
        }
    }).detach();
}

void SearchTab::OpenSelectedVideo() {
    int sel = GetSelectedIndex(lvResults_);
    if (sel < 0 || sel >= static_cast<int>(items_.size())) return;
    if (ctx_.openVideoInParse) ctx_.openVideoInParse(items_[sel].bvid);
}

} // namespace bili::ui
