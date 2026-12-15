#include "ui/batch_view.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/listview_helpers.hpp"

namespace bili::ui {

namespace {
constexpr const wchar_t* kBatchClass = L"BiliDesktopBatchView";
enum {
    IDC_BROWSE = 1001,
    IDC_SEL_ALL,
    IDC_SEL_NONE,
    IDC_MODE,
    IDC_FORMAT,
    IDC_JOBS,
    IDC_START,
    IDC_STOP,
    IDC_QUEUE,
};
} // namespace

BatchView::BatchView(AppContext& ctx) : ctx_(ctx) {}

BatchView::~BatchView() {
    if (alive_) alive_->store(false);
    stopFlag_.store(true);
    if (worker_.joinable()) worker_.join();
}

HWND BatchView::Create(HWND parent) {
    RegisterClassOnce(ctx_.hInstance, kBatchClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    hwnd_ = CreateWindowExW(0, kBatchClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 600, 400, parent, nullptr, ctx_.hInstance, this);
    return hwnd_;
}

LRESULT CALLBACK BatchView::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    BatchView* self = reinterpret_cast<BatchView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<BatchView*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT BatchView::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;
    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            NONCLIENTMETRICSW ncm{sizeof(ncm)};
            SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi_);
            font_ = CreateFontIndirectW(&ncm.lfMessageFont);

            editDir_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_READONLY, 0, 0, 100, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            btnBrowse_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 80, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BROWSE), ctx_.hInstance, nullptr);
            btnSelectAll_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 80, 26, hwnd_, reinterpret_cast<HMENU>(IDC_SEL_ALL), ctx_.hInstance, nullptr);
            btnSelectNone_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 80, 26, hwnd_, reinterpret_cast<HMENU>(IDC_SEL_NONE), ctx_.hInstance, nullptr);
            lblMode_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 70, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbMode_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 110, 200, hwnd_, reinterpret_cast<HMENU>(IDC_MODE), ctx_.hInstance, nullptr);
            lblFormat_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 70, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbFormat_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 110, 200, hwnd_, reinterpret_cast<HMENU>(IDC_FORMAT), ctx_.hInstance, nullptr);
            audioOpts_.Create(hwnd_, ctx_.hInstance, font_);
            lvJobs_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS, 0, 0, 400, 200, hwnd_, reinterpret_cast<HMENU>(IDC_JOBS), ctx_.hInstance, nullptr);
            SetupReportListView(lvJobs_, true, false);
            AddListViewColumn(lvJobs_, 0, "", Scale(36, dpi_));
            AddListViewColumn(lvJobs_, 1, Localizer::Translate("分 P"), Scale(280, dpi_));
            AddListViewColumn(lvJobs_, 2, Localizer::Translate("状态"), Scale(300, dpi_));

            btnStart_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 96, 28, hwnd_, reinterpret_cast<HMENU>(IDC_START), ctx_.hInstance, nullptr);
            btnStop_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, 0, 0, 96, 28, hwnd_, reinterpret_cast<HMENU>(IDC_STOP), ctx_.hInstance, nullptr);
            btnQueue_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 28, hwnd_, reinterpret_cast<HMENU>(IDC_QUEUE), ctx_.hInstance, nullptr);
            lblSummary_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 200, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            lblHint_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 400, 20, hwnd_, nullptr, ctx_.hInstance, nullptr);

            SetFontAllChildren(hwnd_, font_);
            SetupComboDropHeight(cbMode_);
            SetupComboDropHeight(cbFormat_);
            EnableTabPageTheme(hwnd_);
            SetTextUtf8(editDir_, ctx_.settings.downloadDirectory);
            RefreshLabels();
            return 0;
        }
        case WM_DESTROY:
            if (font_) { DeleteObject(font_); font_ = nullptr; }
            return 0;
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
            if (id == IDC_BROWSE && code == BN_CLICKED) {
                auto picked = PickFolderDialog(GetAncestor(hwnd_, GA_ROOT), Localizer::Translate("选择目录"), GetTextUtf8(editDir_));
                if (picked) SetTextUtf8(editDir_, *picked);
            } else if (id == IDC_SEL_ALL && code == BN_CLICKED) {
                SetAllRowCheckboxes(lvJobs_, true);
            } else if (id == IDC_SEL_NONE && code == BN_CLICKED) {
                SetAllRowCheckboxes(lvJobs_, false);
            } else if (id == IDC_MODE && code == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0));
                audioOpts_.SetVisible(sel == 2);
                Layout();
            } else if (id == IDC_START && code == BN_CLICKED) {
                StartDownload();
            } else if (id == IDC_STOP && code == BN_CLICKED) {
                StopDownload();
            } else if (id == IDC_QUEUE && code == BN_CLICKED) {
                if (ctx_.openDownloadQueue) ctx_.openDownloadQueue();
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void BatchView::UpdateFont(const UiFonts& fonts) {
    dpi_ = fonts.dpi;
    SetFontAllChildren(hwnd_, fonts.regular);
    Layout();
}

void BatchView::PopulateComboLabels() {
    int modeSel = std::max(0, static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbMode_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"音视频", "仅视频", "仅音频"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbMode_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbMode_, CB_SETCURSEL, modeSel, 0);

    int fmtSel = std::max(0, static_cast<int>(SendMessageW(cbFormat_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbFormat_, CB_RESETCONTENT, 0, 0);
    auto autoW = Localizer::TranslateW("自动");
    SendMessageW(cbFormat_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(autoW.c_str()));
    SendMessageW(cbFormat_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MP4 / M4A"));
    SendMessageW(cbFormat_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MKV"));
    SendMessageW(cbFormat_, CB_SETCURSEL, fmtSel, 0);
}

void BatchView::RefreshLabels() {
    SetTextUtf8(btnBrowse_, Localizer::Translate("选择目录"));
    SetTextUtf8(btnSelectAll_, Localizer::Translate("全选"));
    SetTextUtf8(btnSelectNone_, Localizer::Translate("取消全选"));
    SetTextUtf8(lblMode_, Localizer::Translate("下载内容"));
    SetTextUtf8(lblFormat_, Localizer::Translate("输出格式"));
    SetTextUtf8(btnStart_, Localizer::Translate("开始下载"));
    SetTextUtf8(btnStop_, Localizer::Translate("停止排队"));
    SetTextUtf8(btnQueue_, Localizer::Translate("下载任务"));
    SetTextUtf8(lblHint_, Localizer::Translate("默认下载当前账号可获取的最高画质与音质，已存在的文件将自动跳过。"));
    SetListViewColumnText(lvJobs_, 0, Localizer::Translate("选择"));
    SetListViewColumnText(lvJobs_, 1, Localizer::Translate("分 P"));
    SetListViewColumnText(lvJobs_, 2, Localizer::Translate("状态"));
    PopulateComboLabels();
    audioOpts_.RefreshLabels();
    Layout();
}

void BatchView::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int gap = Scale(8, dpi_);
    int rowH = Scale(26, dpi_);
    int y = 0;

    int browseW = MeasureButtonWidth(btnBrowse_, dpi_, 88);
    MoveWindow(editDir_, 0, y, std::max(80, w - browseW - gap), rowH, TRUE);
    MoveWindow(btnBrowse_, w - browseW, y, browseW, rowH, TRUE);
    y += rowH + gap;

    int x = 0;
    int allW = MeasureButtonWidth(btnSelectAll_, dpi_, 74);
    int noneW = MeasureButtonWidth(btnSelectNone_, dpi_, 82);
    int mLblW = MeasureTextWidth(lblMode_, dpi_) + Scale(6, dpi_);
    int fLblW = MeasureTextWidth(lblFormat_, dpi_) + Scale(6, dpi_);
    MoveWindow(btnSelectAll_, x, y, allW, rowH, TRUE); x += allW + gap;
    MoveWindow(btnSelectNone_, x, y, noneW, rowH, TRUE); x += noneW + gap * 2;
    MoveWindow(lblMode_, x, y, mLblW, rowH, TRUE); x += mLblW + Scale(4, dpi_);
    MoveWindow(cbMode_, x, y, Scale(125, dpi_), rowH, TRUE); x += Scale(125, dpi_) + gap * 2;
    MoveWindow(lblFormat_, x, y, fLblW, rowH, TRUE); x += fLblW + Scale(4, dpi_);
    MoveWindow(cbFormat_, x, y, Scale(110, dpi_), rowH, TRUE);
    y += rowH + gap;

    if (audioOpts_.IsVisible()) {
        audioOpts_.Layout(0, y, w, dpi_);
        y += audioOpts_.PreferredHeight(dpi_) + gap;
    }

    int bottomH = rowH + gap + Scale(20, dpi_);
    int lvH = std::max(Scale(100, dpi_), h - y - bottomH - gap);
    MoveWindow(lvJobs_, 0, y, w, lvH, TRUE);
    int col0 = Scale(46, dpi_);
    int rem = std::max(100, w - col0 - Scale(24, dpi_));
    ListView_SetColumnWidth(lvJobs_, 0, col0);
    ListView_SetColumnWidth(lvJobs_, 1, rem * 2 / 5);
    ListView_SetColumnWidth(lvJobs_, 2, rem * 3 / 5);
    y += lvH + gap;

    x = 0;
    for (HWND b : {btnStart_, btnStop_, btnQueue_}) {
        int actW = MeasureButtonWidth(b, dpi_, 86);
        MoveWindow(b, x, y, actW, rowH, TRUE);
        x += actW + gap;
    }
    MoveWindow(lblSummary_, x, y, std::max(80, w - x), rowH, TRUE);
    y += rowH + Scale(6, dpi_);

    MoveWindow(lblHint_, 0, y, w, Scale(20, dpi_), TRUE);
}

void BatchView::SetJobs(std::vector<BatchJobItem> jobs, std::optional<FavoriteTarget> favTarget, const std::string& initialDir) {
    if (running_.load()) return;
    jobs_ = std::move(jobs);
    favoriteTarget_ = favTarget;
    if (!initialDir.empty()) SetTextUtf8(editDir_, initialDir);
    else if (GetTextUtf8(editDir_).empty()) SetTextUtf8(editDir_, ctx_.settings.downloadDirectory);

    ListView_DeleteAllItems(lvJobs_);
    for (size_t i = 0; i < jobs_.size(); ++i) {
        InsertListViewRow(lvJobs_, static_cast<int>(i), {"", jobs_[i].label, Localizer::Dynamic(jobs_[i].status)}, static_cast<LPARAM>(i), jobs_[i].selected);
    }
    SetTextUtf8(lblSummary_, Localizer::Dynamic("共 " + std::to_string(jobs_.size()) + " 个任务"));
}

void BatchView::SyncSelectionFromList() {
    int count = ListView_GetItemCount(lvJobs_);
    for (int i = 0; i < count && i < static_cast<int>(jobs_.size()); ++i) {
        jobs_[i].selected = ListView_GetCheckState(lvJobs_, i) != 0;
    }
}

void BatchView::StartDownload() {
    if (running_.load()) return;
    SyncSelectionFromList();
    std::string dir = Trim(GetTextUtf8(editDir_));
    if (dir.empty() || !std::filesystem::exists(PathFromUtf8(dir))) {
        ShowInfoDialog(GetAncestor(hwnd_, GA_ROOT), "BiliDesktop", Localizer::Translate("下载目录不存在。"), true);
        return;
    }
    bool anySelected = false;
    for (const auto& j : jobs_) if (j.selected) { anySelected = true; break; }
    if (!anySelected) {
        SetTextUtf8(lblSummary_, Localizer::Translate("请至少选择一个任务。"));
        return;
    }

    int modeIdx = std::max(0, static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0)));
    int fmtIdx = std::max(0, static_cast<int>(SendMessageW(cbFormat_, CB_GETCURSEL, 0, 0)));
    BatchFormat fmt = fmtIdx == 1 ? BatchFormat::Mp4 : (fmtIdx == 2 ? BatchFormat::Matroska : BatchFormat::Automatic);
    auto audioMetaOpts = audioOpts_.ReadOptions();

    running_.store(true);
    stopFlag_.store(false);
    EnableWindow(btnStart_, FALSE);
    EnableWindow(btnStop_, TRUE);
    if (ctx_.openDownloadQueue) ctx_.openDownloadQueue();

    if (worker_.joinable()) worker_.join();
    auto jobsCopy = jobs_;
    auto favCopy = favoriteTarget_;
    auto alive = alive_;
    HWND viewHwnd = hwnd_;
    worker_ = std::thread([this, alive, viewHwnd, jobsCopy = std::move(jobsCopy), dir, modeIdx, fmt, audioMetaOpts, favCopy]() mutable {
        BatchEngine::RunBatch(
            ctx_.api, ctx_.queue, jobsCopy, PathFromUtf8(dir), modeIdx, fmt, audioMetaOpts, favCopy,
            [this, alive, viewHwnd](size_t idx, const std::string& status) {
                if (!alive->load()) return;
                PostUiTask(viewHwnd, [this, alive, idx, status] {
                    if (!alive->load()) return;
                    if (idx < jobs_.size()) {
                        jobs_[idx].status = status;
                        std::wstring w = Localizer::DynamicW(status);
                        ListView_SetItemText(lvJobs_, static_cast<int>(idx), 2, w.data());
                    }
                });
            },
            [this, alive, viewHwnd](const std::string& summary) {
                if (!alive->load()) return;
                PostUiTask(viewHwnd, [this, alive, summary] {
                    if (!alive->load()) return;
                    SetTextUtf8(lblSummary_, summary);
                });
            },
            &stopFlag_,
            ctx_.backupStore.get());

        if (alive->load()) {
            PostUiTask(viewHwnd, [this, alive] {
                if (!alive->load()) return;
                running_.store(false);
                EnableWindow(btnStart_, TRUE);
                EnableWindow(btnStop_, FALSE);
            });
        }
    });
}

void BatchView::StopDownload() {
    stopFlag_.store(true);
    EnableWindow(btnStop_, FALSE);
}

} // namespace bili::ui
