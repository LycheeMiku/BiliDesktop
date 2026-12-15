#include "ui/download_queue_window.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/listview_helpers.hpp"

#include <set>

namespace bili::ui {

namespace {
constexpr const wchar_t* kQueueClass = L"BiliDesktopDownloadQueue";
constexpr UINT_PTR kQueueRefreshTimer = 1;
enum {
    IDC_TASKS = 3401,
    IDC_PAUSE,
    IDC_RESUME,
    IDC_RETRY,
    IDC_CANCEL,
    IDC_OPEN,
    IDC_FOLDER,
    IDC_REMOVE,
    IDC_DELETE,
};
} // namespace

DownloadQueueWindow::DownloadQueueWindow(AppContext& ctx) : ctx_(ctx) {}

DownloadQueueWindow::~DownloadQueueWindow() {
    if (queueListenerId_) ctx_.queue.RemoveListener(queueListenerId_);
    if (langListenerId_) Localizer::RemoveListener(langListenerId_);
    if (progressTheme_) CloseThemeData(progressTheme_);
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
}

void DownloadQueueWindow::ShowOrActivate(HWND owner) {
    if (hwnd_ && IsWindow(hwnd_)) {
        ShowWindow(hwnd_, SW_SHOW);
        if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
        RefreshList();
        return;
    }
    RegisterClassOnce(ctx_.hInstance, kQueueClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetWindowDpiSafe(owner);
    int w = Scale(1080, dpi);
    int h = Scale(560, dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    CreateWindowExW(0, kQueueClass, Localizer::TranslateW("下载任务").c_str(),
                    WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y, w, h, nullptr, nullptr, ctx_.hInstance, this);
}

LRESULT CALLBACK DownloadQueueWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<DownloadQueueWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<DownloadQueueWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DownloadQueueWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;
    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            fonts_.CreateForDpi(dpi_);
            progressTheme_ = OpenThemeData(hwnd_, L"PROGRESS");

            lvTasks_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS,
                                       0, 0, 800, 400, hwnd_, reinterpret_cast<HMENU>(IDC_TASKS), ctx_.hInstance, nullptr);
            SetupReportListView(lvTasks_, true, false);
            AddListViewColumn(lvTasks_, 0, "", Scale(34, dpi_));
            AddListViewColumn(lvTasks_, 1, Localizer::Translate("名称"), Scale(280, dpi_));
            AddListViewColumn(lvTasks_, 2, Localizer::Translate("状态"), Scale(190, dpi_));
            AddListViewColumn(lvTasks_, 3, Localizer::Translate("进度"), Scale(120, dpi_));
            AddListViewColumn(lvTasks_, 4, Localizer::Translate("大小"), Scale(160, dpi_));
            AddListViewColumn(lvTasks_, 5, Localizer::Translate("速度"), Scale(95, dpi_));
            AddListViewColumn(lvTasks_, 6, Localizer::Translate("连接"), Scale(60, dpi_));
            AddListViewColumn(lvTasks_, 7, Localizer::Translate("预计剩余"), Scale(84, dpi_));
            EnableHeaderCheckbox(lvTasks_);

            auto mkBtn = [&](int id) {
                return CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                       0, 0, 88, 28, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), ctx_.hInstance, nullptr);
            };
            btnPause_ = mkBtn(IDC_PAUSE);
            btnResume_ = mkBtn(IDC_RESUME);
            btnRetry_ = mkBtn(IDC_RETRY);
            btnCancel_ = mkBtn(IDC_CANCEL);
            btnOpen_ = mkBtn(IDC_OPEN);
            btnFolder_ = mkBtn(IDC_FOLDER);
            btnRemove_ = mkBtn(IDC_REMOVE);
            btnDelete_ = mkBtn(IDC_DELETE);
            lblStatus_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 600, 22, hwnd_, nullptr, ctx_.hInstance, nullptr);

            SetFontAllChildren(hwnd_, fonts_.regular);
            RefreshLabels();
            RefreshList();
            if (auto warn = ctx_.queue.HistoryWarning()) SetTextUtf8(lblStatus_, Localizer::Dynamic(*warn));

            queueListenerId_ = ctx_.queue.AddListener([this] {
                if (hwnd_ && IsWindow(hwnd_) && !refreshPosted_.exchange(true)) {
                    PostUiTask(hwnd_, [this] {
                        refreshPosted_.store(false);
                        int64_t now = UnixNowMillis();
                        if (now - lastRefreshMs_ >= 150) RefreshList();
                    });
                }
            });
            langListenerId_ = Localizer::AddListener([this] {
                if (hwnd_ && IsWindow(hwnd_)) {
                    PostUiTask(hwnd_, [this] { RefreshLabels(); });
                }
            });
            SetTimer(hwnd_, kQueueRefreshTimer, 500, nullptr);
            Layout();
            return 0;
        }
        case WM_TIMER:
            if (wParam == kQueueRefreshTimer && IsWindowVisible(hwnd_)) RefreshList();
            return 0;
        case WM_SIZE:
            Layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lParam);
            mm->ptMinTrackSize.x = Scale(800, dpi_);
            mm->ptMinTrackSize.y = Scale(400, dpi_);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            if (HIWORD(wParam) == BN_CLICKED) {
                switch (id) {
                    case IDC_PAUSE: PerformPause(); break;
                    case IDC_RESUME: PerformResume(); break;
                    case IDC_RETRY: PerformRetry(); break;
                    case IDC_CANCEL: PerformCancel(); break;
                    case IDC_OPEN: PerformOpen(); break;
                    case IDC_FOLDER: PerformOpenFolder(); break;
                    case IDC_REMOVE: PerformRemove(); break;
                    case IDC_DELETE: PerformDelete(); break;
                }
            }
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (nm->hwndFrom == ListView_GetHeader(lvTasks_) && nm->code == HDN_ITEMSTATEICONCLICK) {
                bool next = !GetHeaderCheckbox(lvTasks_);
                suppressCheckSync_ = true;
                SetAllRowCheckboxes(lvTasks_, next);
                suppressCheckSync_ = false;
                return 0;
            }
            if (nm->idFrom == IDC_TASKS && nm->code == LVN_ITEMCHANGED) {
                if (!suppressCheckSync_) {
                    auto* lvn = reinterpret_cast<NMLISTVIEW*>(lParam);
                    if ((lvn->uChanged & LVIF_STATE) && ((lvn->uNewState ^ lvn->uOldState) & LVIS_STATEIMAGEMASK)) {
                        SyncHeaderCheckboxFromRows(lvTasks_);
                    }
                }
            } else if (nm->idFrom == IDC_TASKS && nm->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lParam);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM) && cd->iSubItem == 3) {
                    size_t row = static_cast<size_t>(cd->nmcd.dwItemSpec);
                    if (row < snapshots_.size()) {
                        RECT subRc{};
                        ListView_GetSubItemRect(lvTasks_, static_cast<int>(row), 3, LVIR_BOUNDS, &subRc);
                        DrawThemedProgressCell(cd->nmcd.hdc, subRc, snapshots_[row].percent, progressTheme_);
                        return CDRF_SKIPDEFAULT;
                    }
                }
            }
            return 0;
        }
        case WM_CLOSE:
            ShowWindow(hwnd_, SW_HIDE);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, kQueueRefreshTimer);
            if (queueListenerId_) { ctx_.queue.RemoveListener(queueListenerId_); queueListenerId_ = 0; }
            if (langListenerId_) { Localizer::RemoveListener(langListenerId_); langListenerId_ = 0; }
            if (progressTheme_) { CloseThemeData(progressTheme_); progressTheme_ = nullptr; }
            hwnd_ = nullptr;
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void DownloadQueueWindow::RefreshLabels() {
    if (!hwnd_) return;
    SetTextUtf8(hwnd_, Localizer::Translate("下载任务"));
    SetListViewColumnText(lvTasks_, 1, Localizer::Translate("名称"));
    SetListViewColumnText(lvTasks_, 2, Localizer::Translate("状态"));
    SetListViewColumnText(lvTasks_, 3, Localizer::Translate("进度"));
    SetListViewColumnText(lvTasks_, 4, Localizer::Translate("大小"));
    SetListViewColumnText(lvTasks_, 5, Localizer::Translate("速度"));
    SetListViewColumnText(lvTasks_, 6, Localizer::Translate("连接"));
    SetListViewColumnText(lvTasks_, 7, Localizer::Translate("预计剩余"));
    SetTextUtf8(btnPause_, Localizer::Translate("暂停"));
    SetTextUtf8(btnResume_, Localizer::Translate("继续"));
    SetTextUtf8(btnRetry_, Localizer::Translate("重试"));
    SetTextUtf8(btnCancel_, Localizer::Translate("取消"));
    SetTextUtf8(btnOpen_, Localizer::Translate("打开文件"));
    SetTextUtf8(btnFolder_, Localizer::Translate("打开文件夹"));
    SetTextUtf8(btnRemove_, Localizer::Translate("移除记录"));
    SetTextUtf8(btnDelete_, Localizer::Translate("删除文件"));
    Layout();
    RefreshList();
}

void DownloadQueueWindow::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int pad = Scale(16, dpi_);
    int innerW = std::max(100, w - pad * 2);
    int btnH = Scale(28, dpi_);
    int statusH = Scale(22, dpi_);
    int lvH = std::max(Scale(150, dpi_), h - pad * 2 - btnH - statusH - Scale(20, dpi_));

    MoveWindow(lvTasks_, pad, pad, innerW, lvH, TRUE);

    int y = pad + lvH + Scale(10, dpi_);
    int x = pad;
    int gap = Scale(8, dpi_);
    HWND btns[] = {btnPause_, btnResume_, btnRetry_, btnCancel_, btnOpen_, btnFolder_, btnRemove_, btnDelete_};
    for (HWND b : btns) {
        int bw = MeasureButtonWidth(b, dpi_, 72);
        MoveWindow(b, x, y, bw, btnH, TRUE);
        x += bw + gap;
    }
    MoveWindow(lblStatus_, pad, y + btnH + Scale(8, dpi_), innerW, statusH, TRUE);
}

void DownloadQueueWindow::RefreshList() {
    if (!lvTasks_) return;
    lastRefreshMs_ = UnixNowMillis();
    std::set<int64_t> checkedIds;
    int oldCount = ListView_GetItemCount(lvTasks_);
    for (int i = 0; i < oldCount && i < static_cast<int>(snapshots_.size()); ++i) {
        if (ListView_GetCheckState(lvTasks_, i)) checkedIds.insert(snapshots_[i].id);
    }
    int selIdx = GetSelectedIndex(lvTasks_);
    int64_t selId = (selIdx >= 0 && selIdx < static_cast<int>(snapshots_.size())) ? snapshots_[selIdx].id : -1;

    auto next = ctx_.queue.Snapshots();
    bool sameOrder = (next.size() == snapshots_.size());
    if (sameOrder) {
        for (size_t i = 0; i < next.size(); ++i) {
            if (next[i].id != snapshots_[i].id) { sameOrder = false; break; }
        }
    }

    auto colsOf = [](const DownloadEntrySnapshot& s) -> std::vector<std::string> {
        return {"", s.title, s.stateText, "", s.progressText, s.speedText, s.connectionsText, s.etaText};
    };

    if (sameOrder) {
        bool anyChanged = false;
        for (size_t i = 0; i < next.size(); ++i) {
            const auto& a = snapshots_[i];
            const auto& b = next[i];
            if (a.title != b.title || a.stateText != b.stateText || a.progressText != b.progressText ||
                a.speedText != b.speedText || a.connectionsText != b.connectionsText || a.etaText != b.etaText ||
                a.percent != b.percent) {
                if (!anyChanged) {
                    SendMessageW(lvTasks_, WM_SETREDRAW, FALSE, 0);
                    anyChanged = true;
                }
                UpdateListViewRow(lvTasks_, static_cast<int>(i), colsOf(b));
            }
        }
        snapshots_ = std::move(next);
        if (anyChanged) {
            SendMessageW(lvTasks_, WM_SETREDRAW, TRUE, 0);
            InvalidateRect(lvTasks_, nullptr, FALSE);
        }
    } else {
        snapshots_ = std::move(next);
        suppressCheckSync_ = true;
        SendMessageW(lvTasks_, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(lvTasks_);
        ListView_SetItemCount(lvTasks_, static_cast<int>(snapshots_.size()));
        for (size_t i = 0; i < snapshots_.size(); ++i) {
            int row = InsertListViewRow(lvTasks_, static_cast<int>(i), colsOf(snapshots_[i]), static_cast<LPARAM>(snapshots_[i].id), checkedIds.contains(snapshots_[i].id));
            if (row >= 0 && snapshots_[i].id == selId) {
                ListView_SetItemState(lvTasks_, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            }
        }
        SyncHeaderCheckboxFromRows(lvTasks_);
        suppressCheckSync_ = false;
        SendMessageW(lvTasks_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(lvTasks_, nullptr, FALSE);
    }
}

std::vector<int64_t> DownloadQueueWindow::TargetEntryIds() const {
    std::vector<int64_t> out;
    for (int idx : GetCheckedOrSelectedIndices(lvTasks_)) {
        if (idx >= 0 && idx < static_cast<int>(snapshots_.size())) out.push_back(snapshots_[idx].id);
    }
    return out;
}

void DownloadQueueWindow::PerformPause() {
    ctx_.queue.PauseMany(TargetEntryIds());
}
void DownloadQueueWindow::PerformResume() {
    ctx_.queue.ResumeMany(TargetEntryIds());
}
void DownloadQueueWindow::PerformRetry() {
    ctx_.queue.RetryMany(TargetEntryIds());
}
void DownloadQueueWindow::PerformCancel() {
    ctx_.queue.CancelMany(TargetEntryIds());
}
void DownloadQueueWindow::PerformOpen() {
    for (int64_t id : TargetEntryIds()) {
        if (auto e = ctx_.queue.Find(id)) {
            auto p = e->Destination();
            if (e->State() == DownloadState::Completed && std::filesystem::exists(PathFromUtf8(p))) {
                OpenPathInExplorer(p, false);
                return;
            }
        }
    }
}
void DownloadQueueWindow::PerformOpenFolder() {
    for (int64_t id : TargetEntryIds()) {
        if (auto e = ctx_.queue.Find(id)) {
            auto p = e->Destination();
            if (std::filesystem::exists(PathFromUtf8(p))) { OpenPathInExplorer(p, true); return; }
            auto parent = PathFromUtf8(p).parent_path();
            if (std::filesystem::exists(parent)) { OpenPathInExplorer(PathToUtf8(parent), false); return; }
        }
    }
}
void DownloadQueueWindow::PerformRemove() {
    auto res = ctx_.queue.RemoveMany(TargetEntryIds());
    if (res.skippedActive > 0) {
        SetTextUtf8(lblStatus_, Localizer::Translate("请先取消下载。"));
    } else if (res.removed > 0) {
        SetTextUtf8(lblStatus_, "");
    }
    RefreshList();
}
void DownloadQueueWindow::PerformDelete() {
    auto ids = TargetEntryIds();
    std::set<int64_t> idSet(ids.begin(), ids.end());
    std::vector<DownloadEntrySnapshot> targets;
    for (const auto& s : snapshots_) {
        if (idSet.contains(s.id) && s.state == DownloadState::Completed) {
            targets.push_back(s);
        }
    }
    if (targets.empty()) return;
    if (!ShowConfirmDialog(hwnd_, Localizer::Translate("删除文件"), Localizer::Translate("确定永久删除所选已完成任务的文件？"))) return;
    std::vector<int64_t> toRemove;
    toRemove.reserve(targets.size());
    for (const auto& s : targets) {
        auto p = PathFromUtf8(s.destination);
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) std::filesystem::remove(p, ec);
        toRemove.push_back(s.id);
    }
    ctx_.queue.RemoveMany(toRemove);
    RefreshList();
}

} // namespace bili::ui
