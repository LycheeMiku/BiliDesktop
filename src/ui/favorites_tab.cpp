#include "ui/favorites_tab.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/listview_helpers.hpp"

#include <set>
#include <thread>

namespace bili::ui {

namespace {
constexpr const wchar_t* kFavTabClass = L"BiliDesktopFavoritesTab";
enum {
    IDC_KIND = 2301,
    IDC_FOLDERS,
    IDC_LOAD,
    IDC_FETCH,
    IDC_CANCEL_FETCH,
    IDC_BROWSE,
    IDC_INTERVAL,
    IDC_ADD_SEL,
    IDC_ADD_ALL,
    IDC_RULES,
    IDC_RUN,
    IDC_TOGGLE,
    IDC_REMOVE,
    IDC_BACK,
};
constexpr int kIntervalMinutes[] = {5, 15, 60, 360, 1440};
} // namespace

FavoritesTab::FavoritesTab(AppContext& ctx) : ctx_(ctx) {}

FavoritesTab::~FavoritesTab() {
    if (fetchCancel_) fetchCancel_->store(true);
}

HWND FavoritesTab::Create(HWND parent) {
    RegisterClassOnce(ctx_.hInstance, kFavTabClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    hwnd_ = CreateWindowExW(0, kFavTabClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 700, 460, parent, nullptr, ctx_.hInstance, this);
    return hwnd_;
}

LRESULT CALLBACK FavoritesTab::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    FavoritesTab* self = reinterpret_cast<FavoritesTab*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<FavoritesTab*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT FavoritesTab::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;
    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            fonts_.CreateForDpi(dpi_);

            cbFolderKind_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 160, 160, hwnd_, reinterpret_cast<HMENU>(IDC_KIND), ctx_.hInstance, nullptr);
            cbFolders_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 220, 240, hwnd_, reinterpret_cast<HMENU>(IDC_FOLDERS), ctx_.hInstance, nullptr);
            btnLoadFolders_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_LOAD), ctx_.hInstance, nullptr);
            btnFetch_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_FETCH), ctx_.hInstance, nullptr);
            btnCancelFetch_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, 0, 0, 82, 26, hwnd_, reinterpret_cast<HMENU>(IDC_CANCEL_FETCH), ctx_.hInstance, nullptr);

            grpBackup_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 600, 300, hwnd_, nullptr, ctx_.hInstance, nullptr);
            editDir_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_READONLY, 0, 0, 400, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            btnBrowse_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 90, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BROWSE), ctx_.hInstance, nullptr);
            lblInterval_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 75, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbInterval_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 100, 180, hwnd_, reinterpret_cast<HMENU>(IDC_INTERVAL), ctx_.hInstance, nullptr);
            btnAddSelected_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 130, 26, hwnd_, reinterpret_cast<HMENU>(IDC_ADD_SEL), ctx_.hInstance, nullptr);
            btnAddAll_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 130, 26, hwnd_, reinterpret_cast<HMENU>(IDC_ADD_ALL), ctx_.hInstance, nullptr);

            lvRules_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS, 0, 0, 500, 180, hwnd_, reinterpret_cast<HMENU>(IDC_RULES), ctx_.hInstance, nullptr);
            SetupReportListView(lvRules_, true, false);
            AddListViewColumn(lvRules_, 0, "", Scale(32, dpi_));
            AddListViewColumn(lvRules_, 1, Localizer::Translate("收藏夹"), Scale(140, dpi_));
            AddListViewColumn(lvRules_, 2, Localizer::Translate("目录"), Scale(190, dpi_));
            AddListViewColumn(lvRules_, 3, Localizer::Translate("间隔(分)"), Scale(70, dpi_));
            AddListViewColumn(lvRules_, 4, Localizer::Translate("启用"), Scale(60, dpi_));
            AddListViewColumn(lvRules_, 5, Localizer::Translate("状态"), Scale(200, dpi_));
            EnableHeaderCheckbox(lvRules_);

            btnRun_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_RUN), ctx_.hInstance, nullptr);
            btnToggle_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_TOGGLE), ctx_.hInstance, nullptr);
            btnRemove_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_REMOVE), ctx_.hInstance, nullptr);

            btnBack_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 86, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BACK), ctx_.hInstance, nullptr);
            lblBatchTitle_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, 0, 400, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            batchView_ = std::make_unique<BatchView>(ctx_);
            batchView_->Create(hwnd_);

            lblStatus_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 500, 22, hwnd_, nullptr, ctx_.hInstance, nullptr);

            SetFontAllChildren(hwnd_, fonts_.regular);
            SendMessageW(lblBatchTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.bold), TRUE);
            for (HWND cb : {cbFolderKind_, cbFolders_, cbInterval_}) SetupComboDropHeight(cb);
            EnsureChildrenClipSiblings(hwnd_);
            SetupGroupBox(grpBackup_, true);
            EnableTabPageTheme(hwnd_);
            SetTextUtf8(editDir_, ctx_.settings.downloadDirectory);
            RefreshLabels();
            SendMessageW(cbInterval_, CB_SETCURSEL, 1, 0);
            RefreshRules();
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
            if (id == IDC_KIND && code == CBN_SELCHANGE) {
                folders_.clear();
                SendMessageW(cbFolders_, CB_RESETCONTENT, 0, 0);
            } else if (id == IDC_LOAD && code == BN_CLICKED) LoadFolders();
            else if (id == IDC_FETCH && code == BN_CLICKED) FetchFolderContents();
            else if (id == IDC_CANCEL_FETCH && code == BN_CLICKED) CancelFetch();
            else if (id == IDC_BROWSE && code == BN_CLICKED) {
                auto p = PickFolderDialog(GetAncestor(hwnd_, GA_ROOT), Localizer::Translate("选择目录"), GetTextUtf8(editDir_));
                if (p) SetTextUtf8(editDir_, *p);
            } else if (id == IDC_ADD_SEL && code == BN_CLICKED) AddSelectedRule();
            else if (id == IDC_ADD_ALL && code == BN_CLICKED) AddAllRules();
            else if (id == IDC_RUN && code == BN_CLICKED) RunSelectedRules();
            else if (id == IDC_TOGGLE && code == BN_CLICKED) ToggleSelectedRules();
            else if (id == IDC_REMOVE && code == BN_CLICKED) RemoveSelectedRules();
            else if (id == IDC_BACK && code == BN_CLICKED) ShowBatchMode(false);
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (nm->hwndFrom == ListView_GetHeader(lvRules_) && nm->code == HDN_ITEMSTATEICONCLICK) {
                bool next = !GetHeaderCheckbox(lvRules_);
                SetAllRowCheckboxes(lvRules_, next);
                return 0;
            }
            if (nm->idFrom == IDC_RULES && nm->code == LVN_ITEMCHANGED) {
                auto* lvn = reinterpret_cast<NMLISTVIEW*>(lParam);
                if ((lvn->uChanged & LVIF_STATE) && ((lvn->uNewState ^ lvn->uOldState) & LVIS_STATEIMAGEMASK)) {
                    SyncHeaderCheckboxFromRows(lvRules_);
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void FavoritesTab::UpdateFont(const UiFonts& fonts) {
    dpi_ = fonts.dpi;
    fonts_.CreateForDpi(dpi_);
    SetFontAllChildren(hwnd_, fonts_.regular);
    SendMessageW(lblBatchTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.bold), TRUE);
    if (batchView_) batchView_->UpdateFont(fonts_);
    Layout();
}

void FavoritesTab::RefreshLabels() {
    int kindSel = std::max(0, static_cast<int>(SendMessageW(cbFolderKind_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbFolderKind_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"创建的收藏夹", "收藏的视频收藏夹"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbFolderKind_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbFolderKind_, CB_SETCURSEL, kindSel, 0);

    int intSel = std::max(0, static_cast<int>(SendMessageW(cbInterval_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbInterval_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"5 分钟", "15 分钟", "1 小时", "6 小时", "24 小时"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbInterval_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbInterval_, CB_SETCURSEL, intSel, 0);

    SetTextUtf8(btnLoadFolders_, Localizer::Translate("读取收藏夹"));
    SetTextUtf8(btnFetch_, Localizer::Translate("读取内容"));
    SetTextUtf8(btnCancelFetch_, Localizer::Translate("取消读取"));
    SetTextUtf8(grpBackup_, Localizer::Translate("自动备份"));
    SetTextUtf8(btnBrowse_, Localizer::Translate("选择目录"));
    SetTextUtf8(lblInterval_, Localizer::Translate("检查间隔"));
    SetTextUtf8(btnAddSelected_, Localizer::Translate("自动备份该收藏夹"));
    SetTextUtf8(btnAddAll_, Localizer::Translate("自动备份所有收藏夹"));
    SetTextUtf8(btnRun_, Localizer::Translate("立即检查"));
    SetTextUtf8(btnToggle_, Localizer::Translate("暂停 / 启用"));
    SetTextUtf8(btnRemove_, Localizer::Translate("删除规则"));
    SetTextUtf8(btnBack_, Localizer::Translate("返回"));

    SetListViewColumnText(lvRules_, 1, Localizer::Translate("收藏夹"));
    SetListViewColumnText(lvRules_, 2, Localizer::Translate("目录"));
    SetListViewColumnText(lvRules_, 3, Localizer::Translate("间隔(分)"));
    SetListViewColumnText(lvRules_, 4, Localizer::Translate("启用"));
    SetListViewColumnText(lvRules_, 5, Localizer::Translate("状态"));

    if (batchView_) batchView_->RefreshLabels();
    Layout();
    RefreshRules();
}

void FavoritesTab::ShowBatchMode(bool show, const std::string& title) {
    inBatchMode_ = show;
    if (!title.empty()) SetTextUtf8(lblBatchTitle_, title);
    int bCmd = show ? SW_HIDE : SW_SHOW;
    for (HWND h : {grpBackup_, editDir_, btnBrowse_, lblInterval_, cbInterval_, btnAddSelected_, btnAddAll_, lvRules_, btnRun_, btnToggle_, btnRemove_}) {
        ShowWindow(h, bCmd);
    }
    ShowWindow(btnBack_, show ? SW_SHOW : SW_HIDE);
    ShowWindow(lblBatchTitle_, show ? SW_SHOW : SW_HIDE);
    if (batchView_) ShowWindow(batchView_->Hwnd(), show ? SW_SHOW : SW_HIDE);
    Layout();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void FavoritesTab::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int gap = Scale(8, dpi_);
    int rowH = Scale(26, dpi_);

    int kindW = Scale(155, dpi_);
    int btnLoadW = MeasureButtonWidth(btnLoadFolders_, dpi_, 86);
    int btnFetchW = MeasureButtonWidth(btnFetch_, dpi_, 82);
    int btnCanW = MeasureButtonWidth(btnCancelFetch_, dpi_, 82);
    int rightBlock = btnLoadW + btnFetchW + btnCanW + gap * 3;
    MoveWindow(cbFolderKind_, 0, 0, kindW, rowH, TRUE);
    MoveWindow(cbFolders_, kindW + gap, 0, std::max(100, w - kindW - rightBlock - gap), rowH, TRUE);
    MoveWindow(btnFetch_, w - btnLoadW - btnFetchW - btnCanW - gap * 2, 0, btnFetchW, rowH, TRUE);
    MoveWindow(btnCancelFetch_, w - btnLoadW - btnCanW - gap, 0, btnCanW, rowH, TRUE);
    MoveWindow(btnLoadFolders_, w - btnLoadW, 0, btnLoadW, rowH, TRUE);

    int topY = rowH + gap;
    int statusH = Scale(22, dpi_);
    int midH = std::max(Scale(160, dpi_), h - topY - statusH - gap);

    if (inBatchMode_) {
        int backW = MeasureButtonWidth(btnBack_, dpi_, 74);
        MoveWindow(btnBack_, 0, topY, backW, rowH, TRUE);
        MoveWindow(lblBatchTitle_, backW + gap, topY, std::max(60, w - backW - gap), rowH, TRUE);
        if (batchView_) MoveWindow(batchView_->Hwnd(), 0, topY + rowH + gap, w, std::max(100, midH - rowH - gap), TRUE);
    } else {
        SetWindowPos(grpBackup_, HWND_BOTTOM, 0, topY, w, midH, SWP_NOACTIVATE);
        int pad = Scale(12, dpi_);
        int gx = pad;
        int gw = std::max(100, w - pad * 2);
        int gy = topY + Scale(22, dpi_);

        int browseW = MeasureButtonWidth(btnBrowse_, dpi_, 88);
        MoveWindow(editDir_, gx, gy, std::max(80, gw - browseW - gap), rowH, TRUE);
        MoveWindow(btnBrowse_, gx + gw - browseW, gy, browseW, rowH, TRUE);
        gy += rowH + gap;

        int ix = gx;
        int intLblW = std::max(Scale(54, dpi_), MeasureTextWidth(lblInterval_, dpi_) + Scale(8, dpi_));
        int intCbW = Scale(104, dpi_);
        int addSelW = MeasureButtonWidth(btnAddSelected_, dpi_, 120);
        int addAllW = MeasureButtonWidth(btnAddAll_, dpi_, 120);
        MoveWindow(lblInterval_, ix, gy, intLblW, rowH, TRUE); ix += intLblW + Scale(4, dpi_);
        MoveWindow(cbInterval_, ix, gy, intCbW, rowH, TRUE); ix += intCbW + Scale(10, dpi_);
        if (ix + addSelW + gap + addAllW > gx + gw) {
            gy += rowH + Scale(6, dpi_);
            ix = gx;
        }
        MoveWindow(btnAddSelected_, ix, gy, addSelW, rowH, TRUE); ix += addSelW + gap;
        MoveWindow(btnAddAll_, ix, gy, addAllW, rowH, TRUE);
        gy += rowH + gap;

        int lvH = std::max(Scale(80, dpi_), topY + midH - gy - rowH - gap - pad);
        MoveWindow(lvRules_, gx, gy, gw, lvH, TRUE);
        int c0 = Scale(34, dpi_), c3 = Scale(78, dpi_), c4 = Scale(68, dpi_);
        int rem = std::max(120, gw - c0 - c3 - c4 - Scale(24, dpi_));
        ListView_SetColumnWidth(lvRules_, 0, c0);
        ListView_SetColumnWidth(lvRules_, 1, rem / 4);
        ListView_SetColumnWidth(lvRules_, 2, rem * 3 / 8);
        ListView_SetColumnWidth(lvRules_, 3, c3);
        ListView_SetColumnWidth(lvRules_, 4, c4);
        ListView_SetColumnWidth(lvRules_, 5, rem * 3 / 8);
        gy += lvH + gap;

        int ax = gx;
        int runW = MeasureButtonWidth(btnRun_, dpi_, 86);
        int togW = MeasureButtonWidth(btnToggle_, dpi_, 96);
        int remW = MeasureButtonWidth(btnRemove_, dpi_, 86);
        MoveWindow(btnRun_, ax, gy, runW, rowH, TRUE); ax += runW + gap;
        MoveWindow(btnToggle_, ax, gy, togW, rowH, TRUE); ax += togW + gap;
        MoveWindow(btnRemove_, ax, gy, remW, rowH, TRUE);
    }

    MoveWindow(lblStatus_, 0, topY + midH + Scale(4, dpi_), w, statusH, TRUE);
}

int FavoritesTab::SelectedIntervalMinutes() const {
    int idx = std::clamp(static_cast<int>(SendMessageW(cbInterval_, CB_GETCURSEL, 0, 0)), 0, 4);
    return kIntervalMinutes[idx];
}

void FavoritesTab::RefreshRules() {
    if (!ctx_.backupStore || !lvRules_) return;
    std::set<int64_t> checkedIds;
    int count = ListView_GetItemCount(lvRules_);
    for (int i = 0; i < count; ++i) {
        if (ListView_GetCheckState(lvRules_, i) && i < static_cast<int>(rules_.size())) {
            checkedIds.insert(rules_[i].id);
        }
    }
    int selIdx = GetSelectedIndex(lvRules_);
    int64_t selId = (selIdx >= 0 && selIdx < static_cast<int>(rules_.size())) ? rules_[selIdx].id : -1;

    try {
        rules_ = ctx_.backupStore->List();
    } catch (...) { return; }

    ListView_DeleteAllItems(lvRules_);
    for (size_t i = 0; i < rules_.size(); ++i) {
        const auto& r = rules_[i];
        int row = InsertListViewRow(lvRules_, static_cast<int>(i), {
            "",
            r.folderTitle,
            r.directory,
            std::to_string(r.intervalMinutes),
            Localizer::Translate(r.enabled ? "已启用" : "已暂停"),
            Localizer::Dynamic(r.status)
        }, static_cast<LPARAM>(r.id), checkedIds.contains(r.id));
        if (row >= 0 && r.id == selId) {
            ListView_SetItemState(lvRules_, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }
    SyncHeaderCheckboxFromRows(lvRules_);
}

void FavoritesTab::LoadFolders() {
    int kind = std::max(0, static_cast<int>(SendMessageW(cbFolderKind_, CB_GETCURSEL, 0, 0)));
    SetTextUtf8(lblStatus_, Localizer::Translate("正在读取收藏夹…"));
    EnableWindow(btnLoadFolders_, FALSE);

    std::thread([this, kind] {
        try {
            auto acc = ctx_.api.GetAccountInfo();
            auto list = (kind == 0) ? ctx_.api.GetFavoriteFolders() : ctx_.api.GetCollectedFavoriteFolders();
            PostUiTask(hwnd_, [this, acc, list = std::move(list)]() mutable {
                EnableWindow(btnLoadFolders_, TRUE);
                folders_ = std::move(list);
                foldersAccountId_ = acc.mid;
                SendMessageW(cbFolders_, CB_RESETCONTENT, 0, 0);
                for (const auto& f : folders_) {
                    auto w = ToWide(f.Label());
                    SendMessageW(cbFolders_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
                }
                if (!folders_.empty()) SendMessageW(cbFolders_, CB_SETCURSEL, 0, 0);
                SetTextUtf8(lblStatus_, Localizer::Dynamic("共读取 " + std::to_string(folders_.size()) + " 个收藏夹"));
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err] {
                EnableWindow(btnLoadFolders_, TRUE);
                SetTextUtf8(lblStatus_, Localizer::Dynamic("读取失败：" + err));
            });
        }
    }).detach();
}

void FavoritesTab::FetchFolderContents() {
    int idx = static_cast<int>(SendMessageW(cbFolders_, CB_GETCURSEL, 0, 0));
    if (idx < 0 || idx >= static_cast<int>(folders_.size())) return;
    auto folder = folders_[idx];
    int64_t accId = foldersAccountId_;
    if (fetchCancel_) fetchCancel_->store(true);
    fetchCancel_ = std::make_shared<std::atomic<bool>>(false);
    auto cancel = fetchCancel_;

    EnableWindow(btnFetch_, FALSE);
    EnableWindow(btnCancelFetch_, TRUE);
    SetTextUtf8(lblStatus_, Localizer::Translate("正在读取收藏夹内容…"));

    std::thread([this, folder, accId, cancel] {
        try {
            auto contents = ctx_.api.GetFavoriteContents(folder.id, [this](int count) {
                PostUiTask(hwnd_, [this, count] {
                    SetTextUtf8(lblStatus_, Localizer::Dynamic("已读取 " + std::to_string(count) + " 条…"));
                });
            }, cancel.get());
            PostUiTask(hwnd_, [this, folder, accId, contents = std::move(contents)]() mutable {
                EnableWindow(btnFetch_, TRUE);
                EnableWindow(btnCancelFetch_, FALSE);
                std::vector<BatchJobItem> jobs;
                for (const auto& v : contents.videos) {
                    BatchJobItem j;
                    j.bvid = v.bvid;
                    j.label = v.title;
                    jobs.push_back(std::move(j));
                }
                auto targetDir = BackupEngine::FolderDirectory(PathFromUtf8(GetTextUtf8(editDir_)), folder.title, folder.id);
                std::filesystem::create_directories(targetDir);
                batchView_->SetJobs(std::move(jobs), FavoriteTarget{accId, folder.id}, PathToUtf8(targetDir));
                ShowBatchMode(true, folder.title);
                SetTextUtf8(lblStatus_, Localizer::Dynamic("视频 " + std::to_string(contents.videos.size()) + "，失效 " + std::to_string(contents.invalid) + "，暂不支持的类型 " + std::to_string(contents.unsupported)));
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err] {
                EnableWindow(btnFetch_, TRUE);
                EnableWindow(btnCancelFetch_, FALSE);
                SetTextUtf8(lblStatus_, Localizer::Dynamic("读取失败：" + err));
            });
        }
    }).detach();
}

void FavoritesTab::CancelFetch() {
    if (fetchCancel_) fetchCancel_->store(true);
    EnableWindow(btnCancelFetch_, FALSE);
}

void FavoritesTab::AddSelectedRule() {
    int idx = static_cast<int>(SendMessageW(cbFolders_, CB_GETCURSEL, 0, 0));
    if (idx < 0 || idx >= static_cast<int>(folders_.size()) || foldersAccountId_ <= 0) {
        SetTextUtf8(lblStatus_, Localizer::Translate("请先读取并选择收藏夹。"));
        return;
    }
    try {
        ctx_.backupStore->Add(foldersAccountId_, folders_[idx], GetTextUtf8(editDir_), SelectedIntervalMinutes());
        RefreshRules();
        if (ctx_.backupEngine) ctx_.backupEngine->TriggerCheckNow();
        SetTextUtf8(lblStatus_, Localizer::Translate("备份规则已添加"));
    } catch (const std::exception& ex) {
        SetTextUtf8(lblStatus_, Localizer::Dynamic(std::string("添加失败：") + ex.what()));
    }
}

void FavoritesTab::AddAllRules() {
    if (folders_.empty() || foldersAccountId_ <= 0) {
        SetTextUtf8(lblStatus_, Localizer::Translate("请先读取并选择收藏夹。"));
        return;
    }
    try {
        int added = ctx_.backupStore->AddMany(foldersAccountId_, folders_, GetTextUtf8(editDir_), SelectedIntervalMinutes());
        int existed = static_cast<int>(folders_.size()) - added;
        RefreshRules();
        if (ctx_.backupEngine) ctx_.backupEngine->TriggerCheckNow();
        SetTextUtf8(lblStatus_, Localizer::Dynamic("添加规则 " + std::to_string(added) + " 条，已存在 " + std::to_string(existed) + " 条"));
    } catch (const std::exception& ex) {
        SetTextUtf8(lblStatus_, Localizer::Dynamic(std::string("添加失败：") + ex.what()));
    }
}

std::vector<BackupRule> FavoritesTab::SelectedOrCheckedRules() const {
    std::vector<BackupRule> out;
    for (int idx : GetCheckedOrSelectedIndices(lvRules_)) {
        if (idx >= 0 && idx < static_cast<int>(rules_.size())) out.push_back(rules_[idx]);
    }
    return out;
}

void FavoritesTab::RunSelectedRules() {
    auto sel = SelectedOrCheckedRules();
    if (sel.empty()) return;
    for (const auto& r : sel) ctx_.backupStore->RunNow(r.id);
    if (ctx_.backupEngine) ctx_.backupEngine->TriggerCheckNow();
    RefreshRules();
}

void FavoritesTab::ToggleSelectedRules() {
    auto sel = SelectedOrCheckedRules();
    if (sel.empty()) return;
    for (const auto& r : sel) ctx_.backupStore->SetEnabled(r.id, !r.enabled);
    if (ctx_.backupEngine) ctx_.backupEngine->TriggerCheckNow();
    RefreshRules();
}

void FavoritesTab::RemoveSelectedRules() {
    auto sel = SelectedOrCheckedRules();
    if (sel.empty() || !ctx_.backupEngine) return;
    auto choice = ShowBackupRemovalDialog(GetAncestor(hwnd_, GA_ROOT), sel.size());
    if (choice == BackupRemoveChoice::Cancel) return;

    bool deleteFiles = (choice == BackupRemoveChoice::DeleteFiles);
    SetTextUtf8(lblStatus_, Localizer::Translate("正在取消备份下载…"));
    EnableWindow(btnRemove_, FALSE);

    std::thread([this, sel, deleteFiles] {
        auto res = ctx_.backupEngine->RemoveRules(sel, deleteFiles);
        PostUiTask(hwnd_, [this, res, deleteFiles] {
            EnableWindow(btnRemove_, TRUE);
            RefreshRules();
            if (!res.error.empty()) {
                SetTextUtf8(lblStatus_, Localizer::Translate("删除未完成，请检查规则和文件：") + res.error);
            } else if (deleteFiles) {
                SetTextUtf8(lblStatus_, Localizer::Format("已删除 {0} 条规则和 {1} 个文件。", {std::to_string(res.deletedRules), std::to_string(res.deletedFiles)}));
            } else {
                SetTextUtf8(lblStatus_, Localizer::Translate("规则已删除，下载已取消，文件已保留。"));
            }
        });
    }).detach();
}

} // namespace bili::ui
