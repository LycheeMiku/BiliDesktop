#include "ui/live_tab.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/listview_helpers.hpp"
#include "ui/live_events_window.hpp"
#include "ui/live_replay_window.hpp"

#include <cmath>
#include <cstdio>
#include <set>
#include <thread>

namespace bili::ui {

namespace {
constexpr const wchar_t* kLiveTabClass = L"BiliDesktopLiveTab";
constexpr UINT_PTR kLiveTimerId = 1;
enum {
    IDC_DIR = 2501,
    IDC_OPEN_DIR,
    IDC_INPUT,
    IDC_ADD,
    IDC_ROOMS,
    IDC_REFRESH,
    IDC_START,
    IDC_STOP,
    IDC_AUTO,
    IDC_REMOVE,
    IDC_EVENTS,
    IDC_REPLAYS,
    IDC_TOGGLE_SETTINGS,
    IDC_MODE,
    IDC_QUALITY,
    IDC_CODEC,
    IDC_PRIORITY,
    IDC_SAVE_OPTS,
    IDC_CUT,
    IDC_CUT_AMT,
    IDC_TITLE_CUT,
    IDC_DANMAKU,
    IDC_COVER,
    IDC_BACKFILL,
    IDC_CLOUD_BACKFILL,
};

int BackfillToComboIndex(LiveBackfillStrategy s) {
    switch (s) {
        case LiveBackfillStrategy::QualityFirst: return 0;
        case LiveBackfillStrategy::AllowDowngrade: return 1;
        case LiveBackfillStrategy::Disabled: return 2;
    }
    return 0;
}

LiveBackfillStrategy ComboIndexToBackfill(int idx) {
    switch (idx) {
        case 1: return LiveBackfillStrategy::AllowDowngrade;
        case 2: return LiveBackfillStrategy::Disabled;
        default: return LiveBackfillStrategy::QualityFirst;
    }
}

std::string FormatBackfillDuration(double seconds) {
    int64_t total = std::max<int64_t>(0, std::llround(seconds));
    if (total < 60) return std::to_string(total) + "s";
    int64_t h = total / 3600;
    int64_t m = (total % 3600) / 60;
    int64_t s = total % 60;
    if (h > 0) return std::to_string(h) + "h" + std::to_string(m) + "m";
    if (s == 0) return std::to_string(m) + "m";
    return std::to_string(m) + "m" + std::to_string(s) + "s";
}

constexpr int kQualityValues[] = {30000, 30000, 25000, 20000, 15000, 10000, 400, 250, 150};
constexpr const char* kCodecValues[] = {"avc", "hevc", "avc-only", "hevc-only"};

std::string BuildPriorityStringFromLevels(const int* levels, size_t count, int maxQuality, const std::string& codec) {
    std::vector<std::string> fmts;
    if (codec == "hevc") fmts = {"hevc", "avc"};
    else if (codec == "avc-only") fmts = {"avc"};
    else if (codec == "hevc-only") fmts = {"hevc"};
    else fmts = {"avc", "hevc"};

    std::string out;
    for (size_t i = 0; i < count; ++i) {
        int lvl = levels[i];
        if (lvl > maxQuality) continue;
        for (const auto& f : fmts) {
            if (!out.empty()) out.push_back(',');
            out += f + std::to_string(lvl);
        }
    }
    return out;
}

std::string BuildPriorityString(int maxQuality, const std::string& codec) {
    static constexpr int kLevels[] = {30000, 25000, 20000, 15000, 10000, 400, 250, 150};
    return BuildPriorityStringFromLevels(kLevels, std::size(kLevels), maxQuality, codec);
}

std::string BuildLegacyPriorityString(int maxQuality, const std::string& codec) {
    static constexpr int kLegacyLevels[] = {30000, 20000, 10000, 400, 250, 150};
    return BuildPriorityStringFromLevels(kLegacyLevels, std::size(kLegacyLevels), maxQuality, codec);
}
} // namespace

LiveTab::LiveTab(AppContext& ctx) : ctx_(ctx) {}

LiveTab::~LiveTab() {
    if (hwnd_) KillTimer(hwnd_, kLiveTimerId);
}

HWND LiveTab::Create(HWND parent) {
    RegisterClassOnce(ctx_.hInstance, kLiveTabClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    hwnd_ = CreateWindowExW(0, kLiveTabClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 700, 460, parent, nullptr, ctx_.hInstance, this);
    return hwnd_;
}

LRESULT CALLBACK LiveTab::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LiveTab* self = reinterpret_cast<LiveTab*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<LiveTab*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT LiveTab::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;
    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            fonts_.CreateForDpi(dpi_);

            editDir_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_READONLY, 0, 0, 400, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            btnDir_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_DIR), ctx_.hInstance, nullptr);
            btnOpenDir_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 108, 26, hwnd_, reinterpret_cast<HMENU>(IDC_OPEN_DIR), ctx_.hInstance, nullptr);

            editInput_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 400, 26, hwnd_, reinterpret_cast<HMENU>(IDC_INPUT), ctx_.hInstance, nullptr);
            btnAdd_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_ADD), ctx_.hInstance, nullptr);
            EnableEnterSubmit(editInput_, [this] { if (!roomBusy_) AddRoom(); });

            lvRooms_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS, 0, 0, 600, 180, hwnd_, reinterpret_cast<HMENU>(IDC_ROOMS), ctx_.hInstance, nullptr);
            SetupReportListView(lvRooms_, true, false);
            AddListViewColumn(lvRooms_, 0, "", Scale(36, dpi_));
            AddListViewColumn(lvRooms_, 1, Localizer::Translate("房间号"), Scale(74, dpi_));
            AddListViewColumn(lvRooms_, 2, Localizer::Translate("主播"), Scale(110, dpi_));
            AddListViewColumn(lvRooms_, 3, Localizer::Translate("标题"), Scale(152, dpi_));
            AddListViewColumn(lvRooms_, 4, Localizer::Translate("直播状态"), Scale(76, dpi_));
            AddListViewColumn(lvRooms_, 5, Localizer::Translate("录制状态"), Scale(168, dpi_));
            AddListViewColumn(lvRooms_, 6, Localizer::Translate("自动录制"), Scale(76, dpi_));
            AddListViewColumn(lvRooms_, 7, Localizer::Translate("实时带宽"), Scale(86, dpi_));
            AddListViewColumn(lvRooms_, 8, Localizer::Translate("录制速度"), Scale(80, dpi_));

            btnRefresh_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 82, 26, hwnd_, reinterpret_cast<HMENU>(IDC_REFRESH), ctx_.hInstance, nullptr);
            btnStart_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 82, 26, hwnd_, reinterpret_cast<HMENU>(IDC_START), ctx_.hInstance, nullptr);
            btnStop_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 82, 26, hwnd_, reinterpret_cast<HMENU>(IDC_STOP), ctx_.hInstance, nullptr);
            btnAuto_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_AUTO), ctx_.hInstance, nullptr);
            btnRemove_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 82, 26, hwnd_, reinterpret_cast<HMENU>(IDC_REMOVE), ctx_.hInstance, nullptr);
            btnEvents_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 92, 26, hwnd_, reinterpret_cast<HMENU>(IDC_EVENTS), ctx_.hInstance, nullptr);
            btnReplays_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 92, 26, hwnd_, reinterpret_cast<HMENU>(IDC_REPLAYS), ctx_.hInstance, nullptr);

            btnToggleSettings_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | BS_LEFT, 0, 0, 160, 24, hwnd_, reinterpret_cast<HMENU>(IDC_TOGGLE_SETTINGS), ctx_.hInstance, nullptr);

            lblMode_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 70, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbMode_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 130, 140, hwnd_, reinterpret_cast<HMENU>(IDC_MODE), ctx_.hInstance, nullptr);
            lblQuality_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 70, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbQuality_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 145, 220, hwnd_, reinterpret_cast<HMENU>(IDC_QUALITY), ctx_.hInstance, nullptr);
            lblCodec_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 70, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbCodec_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 135, 160, hwnd_, reinterpret_cast<HMENU>(IDC_CODEC), ctx_.hInstance, nullptr);
            lblModeDesc_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 500, 20, hwnd_, nullptr, ctx_.hInstance, nullptr);
            lblPriority_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 78, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            editPriority_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 360, 24, hwnd_, reinterpret_cast<HMENU>(IDC_PRIORITY), ctx_.hInstance, nullptr);
            btnSaveOptions_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 110, 24, hwnd_, reinterpret_cast<HMENU>(IDC_SAVE_OPTS), ctx_.hInstance, nullptr);
            lblCut_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 44, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbCut_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 118, 160, hwnd_, reinterpret_cast<HMENU>(IDC_CUT), ctx_.hInstance, nullptr);
            editCutAmount_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"100", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER, 0, 0, 56, 24, hwnd_, reinterpret_cast<HMENU>(IDC_CUT_AMT), ctx_.hInstance, nullptr);
            cbTitleCut_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 125, 24, hwnd_, reinterpret_cast<HMENU>(IDC_TITLE_CUT), ctx_.hInstance, nullptr);
            cbDanmaku_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 92, 24, hwnd_, reinterpret_cast<HMENU>(IDC_DANMAKU), ctx_.hInstance, nullptr);
            cbCover_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 112, 24, hwnd_, reinterpret_cast<HMENU>(IDC_COVER), ctx_.hInstance, nullptr);
            lblBackfill_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 72, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbBackfill_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 210, 160, hwnd_, reinterpret_cast<HMENU>(IDC_BACKFILL), ctx_.hInstance, nullptr);
            cbCloudBackfill_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 136, 24, hwnd_, reinterpret_cast<HMENU>(IDC_CLOUD_BACKFILL), ctx_.hInstance, nullptr);
            lblBackfillHint_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 420, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);

            lblStatus_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 500, 20, hwnd_, nullptr, ctx_.hInstance, nullptr);
            lblNotice_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 500, 20, hwnd_, nullptr, ctx_.hInstance, nullptr);

            SetFontAllChildren(hwnd_, fonts_.regular);
            for (HWND cb : {cbMode_, cbQuality_, cbCodec_, cbCut_, cbBackfill_}) SetupComboDropHeight(cb);
            EnableTabPageTheme(hwnd_);
            RefreshLabels();
            if (ctx_.liveEngine) {
                SetTextUtf8(editDir_, ctx_.liveEngine->DirectoryPath());
                SetupOptionsFromEngine();
                RefreshRooms();
                SetTimer(hwnd_, kLiveTimerId, 1000, nullptr);
            } else {
                SetTextUtf8(lblStatus_, Localizer::Dynamic("直播录制不可用：" + ctx_.liveUnavailableReason));
                SetRoomBusy(true);
                EnableWindow(btnStop_, FALSE);
                EnableWindow(btnEvents_, FALSE);
            }
            return 0;
        }
        case WM_TIMER:
            if (wParam == kLiveTimerId && IsWindowVisible(hwnd_)) RefreshRooms();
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
            if (id == IDC_DIR && code == BN_CLICKED && ctx_.liveEngine) {
                auto p = PickFolderDialog(GetAncestor(hwnd_, GA_ROOT), Localizer::Translate("选择录制目录"), ctx_.liveEngine->DirectoryPath());
                if (p) {
                    try { ctx_.liveEngine->SetDirectory(*p); SetTextUtf8(editDir_, ctx_.liveEngine->DirectoryPath()); SetTextUtf8(lblStatus_, Localizer::Translate("录制目录已更新")); }
                    catch (const std::exception& ex) { SetTextUtf8(lblStatus_, Localizer::Dynamic(ex.what())); }
                }
            } else if (id == IDC_OPEN_DIR && code == BN_CLICKED && ctx_.liveEngine) {
                auto p = ctx_.liveEngine->DirectoryPath();
                if (std::filesystem::exists(PathFromUtf8(p))) OpenPathInExplorer(p, false);
                else SetTextUtf8(lblStatus_, Localizer::Translate("录制目录不存在。"));
            } else if (id == IDC_ADD && code == BN_CLICKED) AddRoom();
            else if (id == IDC_REFRESH && code == BN_CLICKED) RefreshSelected();
            else if (id == IDC_START && code == BN_CLICKED) StartSelected();
            else if (id == IDC_STOP && code == BN_CLICKED) StopSelected();
            else if (id == IDC_AUTO && code == BN_CLICKED) ToggleAutoSelected();
            else if (id == IDC_REMOVE && code == BN_CLICKED) RemoveSelected();
            else if (id == IDC_EVENTS && code == BN_CLICKED) OpenEvents();
            else if (id == IDC_REPLAYS && code == BN_CLICKED) OpenReplays();
            else if (id == IDC_TOGGLE_SETTINGS && code == BN_CLICKED) {
                settingsExpanded_ = !settingsExpanded_;
                int cmd = settingsExpanded_ ? SW_SHOW : SW_HIDE;
                for (HWND h : {lblMode_, cbMode_, lblQuality_, cbQuality_, lblCodec_, cbCodec_, lblModeDesc_,
                               lblPriority_, editPriority_, btnSaveOptions_, lblCut_, cbCut_, editCutAmount_,
                               cbTitleCut_, cbDanmaku_, cbCover_, lblBackfill_, cbBackfill_, cbCloudBackfill_, lblBackfillHint_}) {
                    ShowWindow(h, cmd);
                }
                RefreshLabels();
                Layout();
                InvalidateRect(hwnd_, nullptr, TRUE);
            } else if (id == IDC_MODE && code == CBN_SELCHANGE) UpdateModeDescription();
            else if ((id == IDC_QUALITY || id == IDC_CODEC) && code == CBN_SELCHANGE) UpdatePresetPriority();
            else if (id == IDC_SAVE_OPTS && code == BN_CLICKED) SaveOptions();
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (nm->idFrom == IDC_ROOMS && nm->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lParam);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
                if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                    size_t row = static_cast<size_t>(cd->nmcd.dwItemSpec);
                    if (row < rooms_.size()) {
                        if (cd->iSubItem == 4) {
                            cd->clrText = rooms_[row].streaming ? RGB(34, 139, 34) : RGB(120, 120, 120);
                            return CDRF_NEWFONT;
                        }
                        if (cd->iSubItem == 5) {
                            if (rooms_[row].recording) cd->clrText = RGB(178, 34, 34);
                            else if (rooms_[row].cloudBackfilling) cd->clrText = RGB(0, 102, 204);
                            else cd->clrText = RGB(120, 120, 120);
                            return CDRF_NEWFONT;
                        }
                    }
                    cd->clrText = GetSysColor(COLOR_WINDOWTEXT);
                    return CDRF_NEWFONT;
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void LiveTab::UpdateFont(const UiFonts& fonts) {
    dpi_ = fonts.dpi;
    fonts_.CreateForDpi(dpi_);
    SetFontAllChildren(hwnd_, fonts_.regular);
    Layout();
}

void LiveTab::RefreshLabels() {
    SetTextUtf8(btnDir_, Localizer::Translate("选择录制目录"));
    SetTextUtf8(btnOpenDir_, Localizer::Translate("打开录制目录"));
    SetEditCueBanner(editInput_, Localizer::Translate("输入直播间号、live.bilibili.com 链接或 b23.tv 短链接"));
    SetTextUtf8(btnAdd_, Localizer::Translate("添加直播间"));
    SetTextUtf8(btnRefresh_, Localizer::Translate("刷新"));
    SetTextUtf8(btnStart_, Localizer::Translate("开始录制"));
    SetTextUtf8(btnStop_, Localizer::Translate("停止录制"));
    SetTextUtf8(btnAuto_, Localizer::Translate("切换自动录制"));
    SetTextUtf8(btnRemove_, Localizer::Translate("移除"));
    SetTextUtf8(btnEvents_, Localizer::Translate("录制记录"));
    SetTextUtf8(btnReplays_, Localizer::Translate("云端回放"));
    SetTextUtf8(btnToggleSettings_, std::string(settingsExpanded_ ? "▾ " : "▸ ") + Localizer::Translate("录制设置"));

    SetTextUtf8(lblMode_, Localizer::Translate("录制模式"));
    SetTextUtf8(lblQuality_, Localizer::Translate("画质预设"));
    SetTextUtf8(lblCodec_, Localizer::Translate("编码预设"));
    SetTextUtf8(lblPriority_, Localizer::Translate("画质优先级"));
    SetTextUtf8(btnSaveOptions_, Localizer::Translate("保存录制设置"));
    SetTextUtf8(lblCut_, Localizer::Translate("分段"));
    SetTextUtf8(cbTitleCut_, Localizer::Translate("标题变化时分段"));
    SetTextUtf8(cbDanmaku_, Localizer::Translate("保存弹幕"));
    SetTextUtf8(cbCover_, Localizer::Translate("保存直播封面"));
    SetTextUtf8(lblBackfill_, Localizer::Translate("开播回溯"));
    SetTextUtf8(cbCloudBackfill_, Localizer::Translate("下播云回放补全"));
    SetTextUtf8(lblBackfillHint_, Localizer::Translate("标准模式生效，不设时长上限；自动适配进度条全程时移与 CDN 历史缓存，停止后自动无损合并。"));
    SetTextUtf8(lblNotice_, Localizer::Translate("提示：录制中不可修改全局设置；停止录制 30 秒后自动尝试无损合并相邻片段，原始片段始终保留。"));

    SetListViewColumnText(lvRooms_, 0, Localizer::Translate("选择"));
    SetListViewColumnText(lvRooms_, 1, Localizer::Translate("房间号"));
    SetListViewColumnText(lvRooms_, 2, Localizer::Translate("主播"));
    SetListViewColumnText(lvRooms_, 3, Localizer::Translate("标题"));
    SetListViewColumnText(lvRooms_, 4, Localizer::Translate("直播状态"));
    SetListViewColumnText(lvRooms_, 5, Localizer::Translate("录制状态"));
    SetListViewColumnText(lvRooms_, 6, Localizer::Translate("自动录制"));
    SetListViewColumnText(lvRooms_, 7, Localizer::Translate("实时带宽"));
    SetListViewColumnText(lvRooms_, 8, Localizer::Translate("录制速度"));

    int mSel = static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0));
    int qSel = static_cast<int>(SendMessageW(cbQuality_, CB_GETCURSEL, 0, 0));
    int cSel = static_cast<int>(SendMessageW(cbCodec_, CB_GETCURSEL, 0, 0));
    int cutSel = static_cast<int>(SendMessageW(cbCut_, CB_GETCURSEL, 0, 0));
    int bfSel = static_cast<int>(SendMessageW(cbBackfill_, CB_GETCURSEL, 0, 0));
    std::string curPrio = GetTextUtf8(editPriority_);

    SendMessageW(cbMode_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"标准模式", "原始数据"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbMode_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbQuality_, CB_RESETCONTENT, 0, 0);
    std::vector<std::string> qLabels = {
        Localizer::Translate("最高可用"), "Dolby · 30000", "HDR · 25000", "4K · 20000", "2K · 15000",
        Localizer::Translate("原画") + " · 10000", Localizer::Translate("蓝光") + " · 400",
        Localizer::Translate("超清") + " · 250", Localizer::Translate("高清") + " · 150"
    };
    for (const auto& s : qLabels) {
        auto w = ToWide(s);
        SendMessageW(cbQuality_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbCodec_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"AVC 优先", "HEVC 优先", "仅 AVC", "仅 HEVC"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbCodec_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbCut_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"不分段", "按时间（分钟）", "按大小（MB）"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbCut_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbBackfill_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"画质优先（默认）", "优先补录（允许降级画质）", "关闭回溯"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbBackfill_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }

    if (mSel >= 0) SendMessageW(cbMode_, CB_SETCURSEL, mSel, 0);
    if (qSel >= 0) SendMessageW(cbQuality_, CB_SETCURSEL, qSel, 0);
    if (cSel >= 0) SendMessageW(cbCodec_, CB_SETCURSEL, cSel, 0);
    if (cutSel >= 0) SendMessageW(cbCut_, CB_SETCURSEL, cutSel, 0);
    if (bfSel >= 0) SendMessageW(cbBackfill_, CB_SETCURSEL, bfSel, 0);
    if (!curPrio.empty()) SetTextUtf8(editPriority_, curPrio);
    UpdateModeDescription();
    Layout();
    RefreshRooms();
}

void LiveTab::SetupOptionsFromEngine() {
    if (!ctx_.liveEngine) return;
    auto opts = ctx_.liveEngine->Options();
    SendMessageW(cbMode_, CB_SETCURSEL, opts.mode == LiveRecordMode::RawData ? 1 : 0, 0);
    SendMessageW(cbCut_, CB_SETCURSEL, static_cast<int>(opts.cut), 0);
    SetTextUtf8(editPriority_, opts.quality);
    SetTextUtf8(editCutAmount_, std::to_string(opts.cutAmount));
    SendMessageW(cbTitleCut_, BM_SETCHECK, opts.cutOnTitle ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(cbDanmaku_, BM_SETCHECK, opts.danmaku ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(cbCover_, BM_SETCHECK, opts.saveCover ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(cbBackfill_, CB_SETCURSEL, BackfillToComboIndex(opts.backfill), 0);
    SendMessageW(cbCloudBackfill_, BM_SETCHECK, opts.cloudReplayBackfill ? BST_CHECKED : BST_UNCHECKED, 0);

    std::string norm;
    for (const auto& t : Split(opts.quality, ',', true)) {
        if (!norm.empty()) norm.push_back(',');
        norm += Trim(t);
    }
    int matchedQ = -1, matchedC = -1;
    for (int qi = 0; qi < static_cast<int>(std::size(kQualityValues)) && matchedQ < 0; ++qi) {
        for (int ci = 0; ci < static_cast<int>(std::size(kCodecValues)); ++ci) {
            if (EqualsIgnoreCaseAscii(BuildPriorityString(kQualityValues[qi], kCodecValues[ci]), norm) ||
                EqualsIgnoreCaseAscii(BuildLegacyPriorityString(kQualityValues[qi], kCodecValues[ci]), norm)) {
                matchedQ = qi; matchedC = ci; break;
            }
        }
    }
    SendMessageW(cbQuality_, CB_SETCURSEL, matchedQ, 0);
    SendMessageW(cbCodec_, CB_SETCURSEL, matchedC, 0);
    UpdateModeDescription();
}

void LiveTab::UpdateModeDescription() {
    int m = static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0));
    SetTextUtf8(lblModeDesc_, Localizer::Translate(m == 1
        ? "原始数据模式：直接保存直播流，不进行修复，也不支持分段；适合保留原始数据以便排查问题。"
        : "标准模式：处理并尝试修复直播流，支持分段；适合日常录制。遇到异常时仍可能产生片段。"));
}

void LiveTab::UpdatePresetPriority() {
    int qi = static_cast<int>(SendMessageW(cbQuality_, CB_GETCURSEL, 0, 0));
    int ci = static_cast<int>(SendMessageW(cbCodec_, CB_GETCURSEL, 0, 0));
    if (qi < 0 || qi >= static_cast<int>(std::size(kQualityValues)) || ci < 0 || ci >= static_cast<int>(std::size(kCodecValues))) return;
    SetTextUtf8(editPriority_, BuildPriorityString(kQualityValues[qi], kCodecValues[ci]));
}

void LiveTab::SaveOptions() {
    if (!ctx_.liveEngine) return;
    try {
        int m = static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0));
        int cut = static_cast<int>(SendMessageW(cbCut_, CB_GETCURSEL, 0, 0));
        int bf = static_cast<int>(SendMessageW(cbBackfill_, CB_GETCURSEL, 0, 0));
        uint32_t amt = static_cast<uint32_t>(std::stoul(Trim(GetTextUtf8(editCutAmount_))));
        LiveRecordingOptions opts;
        opts.mode = (m == 1) ? LiveRecordMode::RawData : LiveRecordMode::Standard;
        opts.quality = Trim(GetTextUtf8(editPriority_));
        opts.cut = static_cast<LiveCuttingMode>(std::clamp(cut, 0, 2));
        opts.cutAmount = amt;
        opts.cutOnTitle = SendMessageW(cbTitleCut_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        opts.danmaku = SendMessageW(cbDanmaku_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        opts.saveCover = SendMessageW(cbCover_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        opts.backfill = ComboIndexToBackfill(bf);
        opts.cloudReplayBackfill = SendMessageW(cbCloudBackfill_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        ctx_.liveEngine->SetOptions(opts);
        SetTextUtf8(lblStatus_, Localizer::Translate("录制设置已保存"));
    } catch (const std::exception& ex) {
        SetTextUtf8(lblStatus_, Localizer::Dynamic(ex.what()));
    }
}

void LiveTab::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int gap = Scale(8, dpi_);
    int rowH = Scale(26, dpi_);
    int y = 0;

    int openW = MeasureButtonWidth(btnOpenDir_, dpi_, 96);
    int dirW = MeasureButtonWidth(btnDir_, dpi_, 96);
    MoveWindow(editDir_, 0, y, std::max(80, w - openW - dirW - gap * 2), rowH, TRUE);
    MoveWindow(btnDir_, w - openW - dirW - gap, y, dirW, rowH, TRUE);
    MoveWindow(btnOpenDir_, w - openW, y, openW, rowH, TRUE);
    y += rowH + gap;

    int addW = MeasureButtonWidth(btnAdd_, dpi_, 90);
    MoveWindow(editInput_, 0, y, std::max(80, w - addW - gap), rowH, TRUE);
    MoveWindow(btnAdd_, w - addW, y, addW, rowH, TRUE);
    y += rowH + gap;

    int settingsH = settingsExpanded_ ? Scale(174, dpi_) : Scale(26, dpi_);
    int bottomTotal = rowH + gap + settingsH + gap + Scale(44, dpi_);
    int lvH = std::max(Scale(108, dpi_), h - y - bottomTotal);
    MoveWindow(lvRooms_, 0, y, w, lvH, TRUE);
    y += lvH + gap;

    int x = 0;
    for (HWND b : {btnRefresh_, btnStart_, btnStop_, btnAuto_, btnRemove_, btnEvents_, btnReplays_}) {
        int bw = MeasureButtonWidth(b, dpi_, 74);
        MoveWindow(b, x, y, bw, rowH, TRUE);
        x += bw + gap;
    }
    y += rowH + gap;

    MoveWindow(btnToggleSettings_, 0, y, MeasureButtonWidth(btnToggleSettings_, dpi_, 140), Scale(24, dpi_), TRUE);
    y += Scale(26, dpi_);

    if (settingsExpanded_) {
        int sx = 0;
        auto placeLabeledCombo = [&](HWND lbl, HWND cb, int cbW) {
            int lw = MeasureTextWidth(lbl, dpi_) + Scale(6, dpi_);
            MoveWindow(lbl, sx, y, lw, rowH, TRUE); sx += lw + Scale(2, dpi_);
            MoveWindow(cb, sx, y, cbW, rowH, TRUE); sx += cbW + Scale(10, dpi_);
        };
        placeLabeledCombo(lblMode_, cbMode_, Scale(120, dpi_));
        placeLabeledCombo(lblQuality_, cbQuality_, Scale(145, dpi_));
        placeLabeledCombo(lblCodec_, cbCodec_, Scale(125, dpi_));
        y += rowH + Scale(4, dpi_);

        MoveWindow(lblModeDesc_, 0, y, w, Scale(20, dpi_), TRUE);
        y += Scale(22, dpi_);

        int plW = std::max(Scale(78, dpi_), MeasureTextWidth(lblPriority_, dpi_) + Scale(8, dpi_));
        int svW = MeasureButtonWidth(btnSaveOptions_, dpi_, 105);
        MoveWindow(lblPriority_, 0, y, plW, rowH, TRUE);
        MoveWindow(editPriority_, plW + Scale(4, dpi_), y, std::max(80, w - plW - svW - Scale(12, dpi_)), rowH, TRUE);
        MoveWindow(btnSaveOptions_, w - svW, y, svW, rowH, TRUE);
        y += rowH + Scale(6, dpi_);

        sx = 0;
        int cutLW = MeasureTextWidth(lblCut_, dpi_) + Scale(6, dpi_);
        MoveWindow(lblCut_, sx, y, cutLW, rowH, TRUE); sx += cutLW + Scale(2, dpi_);
        MoveWindow(cbCut_, sx, y, Scale(125, dpi_), rowH, TRUE); sx += Scale(131, dpi_);
        MoveWindow(editCutAmount_, sx, y, Scale(56, dpi_), rowH, TRUE); sx += Scale(64, dpi_);
        for (HWND cb : {cbTitleCut_, cbDanmaku_, cbCover_}) {
            int cbW = MeasureCheckboxWidth(cb, dpi_, 88);
            MoveWindow(cb, sx, y, cbW, rowH, TRUE);
            sx += cbW + Scale(8, dpi_);
        }
        y += rowH + Scale(6, dpi_);

        sx = 0;
        int bfLW = MeasureTextWidth(lblBackfill_, dpi_) + Scale(8, dpi_);
        int bfCbW = Scale(215, dpi_);
        int cloudCbW = MeasureCheckboxWidth(cbCloudBackfill_, dpi_, 120);
        MoveWindow(lblBackfill_, sx, y, bfLW, rowH, TRUE); sx += bfLW + Scale(2, dpi_);
        MoveWindow(cbBackfill_, sx, y, bfCbW, rowH, TRUE); sx += bfCbW + Scale(10, dpi_);
        MoveWindow(cbCloudBackfill_, sx, y, cloudCbW, rowH, TRUE); sx += cloudCbW + Scale(10, dpi_);
        MoveWindow(lblBackfillHint_, sx, y, std::max(80, w - sx), rowH, TRUE);
        y += rowH + Scale(6, dpi_);
    }

    MoveWindow(lblStatus_, 0, y, w, Scale(20, dpi_), TRUE);
    MoveWindow(lblNotice_, 0, y + Scale(22, dpi_), w, Scale(20, dpi_), TRUE);
}

void LiveTab::SetRoomBusy(bool busy) {
    roomBusy_ = busy;
    BOOL en = busy ? FALSE : TRUE;
    for (HWND h : {editInput_, btnAdd_, btnRefresh_, btnStart_, btnAuto_, btnRemove_}) {
        EnableWindow(h, en);
    }
}

std::vector<std::string> LiveTab::SelectedRoomIds() const {
    std::vector<std::string> ids;
    for (int idx : GetCheckedOrSelectedIndices(lvRooms_)) {
        if (idx >= 0 && idx < static_cast<int>(rooms_.size())) ids.push_back(rooms_[idx].id);
    }
    return ids;
}

void LiveTab::RefreshRooms() {
    if (!ctx_.liveEngine || !lvRooms_) return;
    std::set<std::string> checkedIds;
    int oldCount = ListView_GetItemCount(lvRooms_);
    for (int i = 0; i < oldCount && i < static_cast<int>(rooms_.size()); ++i) {
        if (ListView_GetCheckState(lvRooms_, i)) checkedIds.insert(rooms_[i].id);
    }
    int selIdx = GetSelectedIndex(lvRooms_);
    std::string selId = (selIdx >= 0 && selIdx < static_cast<int>(rooms_.size())) ? rooms_[selIdx].id : "";

    auto nextRooms = ctx_.liveEngine->Rooms();
    bool sameOrder = (nextRooms.size() == rooms_.size());
    if (sameOrder) {
        for (size_t i = 0; i < nextRooms.size(); ++i) {
            if (nextRooms[i].id != rooms_[i].id) { sameOrder = false; break; }
        }
    }
    rooms_ = std::move(nextRooms);

    auto makeCols = [](const LiveRoomState& r) -> std::vector<std::string> {
        std::string bw = "—";
        if (r.recording && r.networkMibps && std::isfinite(*r.networkMibps) && *r.networkMibps >= 0) {
            char b[32]{};
            std::snprintf(b, sizeof(b), "%.2f Mib/s", *r.networkMibps);
            bw = b;
        }
        std::string ratio = "—";
        if (r.recording && r.durationRatio && std::isfinite(*r.durationRatio) && *r.durationRatio >= 0) {
            char b[32]{};
            std::snprintf(b, sizeof(b), "%.0f%%", (*r.durationRatio) * 100.0);
            ratio = b;
        }
        std::string recText = Localizer::Translate(r.recording ? "录制中" : "未录制");
        if (r.recording && r.recordingQn > 0) {
            std::string qLabel = Localizer::Translate(LiveEngine::FormatQnLabel(r.recordingQn));
            std::string detail = qLabel;
            if (!r.recordingFormat.empty()) {
                if (!detail.empty()) detail += "·";
                detail += r.recordingFormat;
            }
            if (!detail.empty()) recText += " (" + detail + ")";
        }
        if (r.recording) {
            if (r.backfilling) {
                if (r.backfillRecoveredSec > 0.0 && r.backfillTotalEstSec > r.backfillRecoveredSec) {
                    recText += " · " + Localizer::Translate("补录") + " " +
                               FormatBackfillDuration(r.backfillRecoveredSec) + "/" +
                               FormatBackfillDuration(r.backfillTotalEstSec);
                } else if (r.backfillRecoveredSec > 0.0) {
                    recText += " · " + Localizer::Translate("补录中") + " " +
                               FormatBackfillDuration(r.backfillRecoveredSec);
                } else {
                    recText += " · " + Localizer::Translate("检测回溯…");
                }
            } else if (r.backfillRecoveredSec > 0.0) {
                recText += " · " + Localizer::Translate("已补录") + " " +
                           FormatBackfillDuration(r.backfillRecoveredSec);
            }
        } else if (r.cloudBackfilling || !r.cloudBackfillStatus.empty()) {
            recText += " · " + Localizer::Dynamic(r.cloudBackfillStatus.empty() ? "检测云回放…" : r.cloudBackfillStatus);
        }
        return {
            "",
            std::to_string(r.roomId),
            r.name,
            r.title,
            Localizer::Translate(r.streaming ? "直播中" : "未开播"),
            recText,
            Localizer::Translate(r.autoRecord ? "已启用" : "已关闭"),
            bw,
            ratio
        };
    };

    if (sameOrder) {
        for (size_t i = 0; i < rooms_.size(); ++i) {
            UpdateListViewRow(lvRooms_, static_cast<int>(i), makeCols(rooms_[i]));
        }
        InvalidateRect(lvRooms_, nullptr, FALSE);
    } else {
        ListView_DeleteAllItems(lvRooms_);
        for (size_t i = 0; i < rooms_.size(); ++i) {
            int row = InsertListViewRow(lvRooms_, static_cast<int>(i), makeCols(rooms_[i]), 0, checkedIds.contains(rooms_[i].id));
            if (row >= 0 && rooms_[i].id == selId) {
                ListView_SetItemState(lvRooms_, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            }
        }
    }

    auto err = ctx_.liveEngine->LastError();
    if (err) {
        shownRecorderError_ = *err;
        SetTextUtf8(lblStatus_, Localizer::Dynamic(*err));
    } else if (!shownRecorderError_.empty()) {
        std::string cur = GetTextUtf8(lblStatus_);
        if (cur == shownRecorderError_ || cur == Localizer::Dynamic(shownRecorderError_)) SetTextUtf8(lblStatus_, "");
        shownRecorderError_.clear();
    }
}

void LiveTab::AddRoom() {
    if (!ctx_.liveEngine || roomBusy_) return;
    std::string input = Trim(GetTextUtf8(editInput_));
    if (input.empty()) return;
    SetRoomBusy(true);
    SetTextUtf8(lblStatus_, Localizer::Translate("正在获取直播间信息…"));
    std::thread([this, input] {
        try {
            ctx_.liveEngine->AddRoom(input);
            PostUiTask(hwnd_, [this] {
                SetRoomBusy(false);
                SetTextUtf8(editInput_, "");
                RefreshRooms();
                SetTextUtf8(lblStatus_, Localizer::Translate("直播间已添加"));
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err] {
                SetRoomBusy(false);
                RefreshRooms();
                SetTextUtf8(lblStatus_, Localizer::Dynamic(err));
            });
        }
    }).detach();
}

void LiveTab::RefreshSelected() {
    if (!ctx_.liveEngine || roomBusy_) return;
    auto ids = SelectedRoomIds();
    if (ids.empty()) { SetTextUtf8(lblStatus_, Localizer::Translate("请选择直播间。")); return; }
    SetRoomBusy(true);
    SetTextUtf8(lblStatus_, Localizer::Translate("正在获取直播间信息…"));
    std::thread([this, ids] {
        std::string errors;
        for (const auto& id : ids) {
            try { ctx_.liveEngine->RefreshRoom(id); }
            catch (const std::exception& ex) { if (!errors.empty()) errors += "；"; errors += ex.what(); }
        }
        PostUiTask(hwnd_, [this, errors] {
            SetRoomBusy(false);
            RefreshRooms();
            SetTextUtf8(lblStatus_, errors.empty() ? Localizer::Translate("已请求刷新直播间状态") : Localizer::Dynamic("刷新失败：" + errors));
        });
    }).detach();
}

void LiveTab::StartSelected() {
    if (!ctx_.liveEngine || roomBusy_) return;
    auto ids = SelectedRoomIds();
    if (ids.empty()) { SetTextUtf8(lblStatus_, Localizer::Translate("请选择直播间。")); return; }
    int ver = ++actionVersion_;
    SetRoomBusy(true);
    SetTextUtf8(lblStatus_, Localizer::Translate("正在获取直播间信息…"));
    std::thread([this, ids, ver] {
        std::string errors;
        for (const auto& id : ids) {
            if (actionVersion_.load() != ver) break;
            try { ctx_.liveEngine->StartRoom(id, [this, ver] { return actionVersion_.load() == ver; }); }
            catch (const std::exception& ex) { if (!errors.empty()) errors += "；"; errors += ex.what(); }
        }
        PostUiTask(hwnd_, [this, errors, ver] {
            SetRoomBusy(false);
            RefreshRooms();
            if (actionVersion_.load() == ver) {
                SetTextUtf8(lblStatus_, errors.empty() ? Localizer::Translate("已请求开始录制") : Localizer::Dynamic(errors));
            }
        });
    }).detach();
}

void LiveTab::StopSelected() {
    if (!ctx_.liveEngine) return;
    auto ids = SelectedRoomIds();
    if (ids.empty()) { SetTextUtf8(lblStatus_, Localizer::Translate("请选择直播间。")); return; }
    ++actionVersion_;
    for (const auto& id : ids) {
        try { ctx_.liveEngine->StopRoom(id); } catch (...) {}
    }
    RefreshRooms();
    SetTextUtf8(lblStatus_, Localizer::Translate("已请求停止录制"));
}

void LiveTab::ToggleAutoSelected() {
    if (!ctx_.liveEngine || roomBusy_) return;
    auto ids = SelectedRoomIds();
    if (ids.empty()) { SetTextUtf8(lblStatus_, Localizer::Translate("请选择直播间。")); return; }
    for (const auto& id : ids) {
        try { ctx_.liveEngine->ToggleAuto(id); } catch (...) {}
    }
    RefreshRooms();
    SetTextUtf8(lblStatus_, Localizer::Translate("自动录制设置已更新"));
}

void LiveTab::RemoveSelected() {
    if (!ctx_.liveEngine || roomBusy_) return;
    auto ids = SelectedRoomIds();
    if (ids.empty()) { SetTextUtf8(lblStatus_, Localizer::Translate("请选择直播间。")); return; }
    std::string errors;
    for (const auto& id : ids) {
        try { ctx_.liveEngine->RemoveRoom(id); }
        catch (const std::exception& ex) { if (!errors.empty()) errors += "；"; errors += ex.what(); }
    }
    RefreshRooms();
    SetTextUtf8(lblStatus_, errors.empty() ? Localizer::Translate("直播间已移除") : Localizer::Dynamic(errors));
}

void LiveTab::OpenEvents() {
    if (!ctx_.liveEngine) return;
    try {
        ShowLiveEventsWindow(ctx_, GetAncestor(hwnd_, GA_ROOT), ctx_.liveEngine->ReadEvents());
    } catch (const std::exception& ex) {
        SetTextUtf8(lblStatus_, Localizer::Dynamic(std::string("读取录制记录失败：") + ex.what()));
    }
}

void LiveTab::OpenReplays() {
    if (!ctx_.liveEngine) return;
    auto ids = SelectedRoomIds();
    if (ids.empty()) {
        SetTextUtf8(lblStatus_, Localizer::Translate("请选择直播间。"));
        return;
    }
    for (const auto& r : rooms_) {
        if (r.id == ids[0]) {
            ShowLiveReplayWindow(ctx_, GetAncestor(hwnd_, GA_ROOT), r);
            return;
        }
    }
}

} // namespace bili::ui
