#include "ui/live_events_window.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"
#include "ui/listview_helpers.hpp"

#include <set>
#include <thread>

namespace bili::ui {

namespace {

constexpr const wchar_t* kLiveEventsClass = L"BiliDesktopLiveEventsWindow";
enum { IDC_EVENTS_LV = 3301, IDC_MERGE };

struct LiveEventsState {
    AppContext* ctx = nullptr;
    HWND hwnd = nullptr;
    UiFonts fonts;
    HWND lv = nullptr;
    HWND btnMerge = nullptr;
    HWND lblHint = nullptr;
    HWND lblStatus = nullptr;
    std::vector<LiveEvent> events;
};

void LayoutEvents(LiveEventsState* st) {
    UINT dpi = GetWindowDpiSafe(st->hwnd);
    RECT rc{};
    GetClientRect(st->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int pad = Scale(16, dpi);
    int innerW = std::max(100, w - pad * 2);
    int rowH = Scale(28, dpi);
    int statusH = Scale(22, dpi);
    int lvH = std::max(Scale(120, dpi), h - pad * 2 - rowH - statusH - Scale(18, dpi));

    MoveWindow(st->lv, pad, pad, innerW, lvH, TRUE);
    int y = pad + lvH + Scale(10, dpi);
    int btnW = Scale(120, dpi);
    MoveWindow(st->btnMerge, pad, y, btnW, rowH, TRUE);
    MoveWindow(st->lblHint, pad + btnW + Scale(12, dpi), y + Scale(4, dpi), std::max(80, innerW - btnW - Scale(12, dpi)), Scale(22, dpi), TRUE);
    y += rowH + Scale(8, dpi);
    MoveWindow(st->lblStatus, pad, y, innerW, statusH, TRUE);
}

LRESULT CALLBACK LiveEventsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<LiveEventsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<LiveEventsState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = GetWindowDpiSafe(hwnd);
            st->fonts.CreateForDpi(dpi);
            HINSTANCE hi = st->ctx->hInstance;

            st->lv = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS,
                                     0, 0, 600, 360, hwnd, reinterpret_cast<HMENU>(IDC_EVENTS_LV), hi, nullptr);
            SetupReportListView(st->lv, false, true);
            AddListViewColumn(st->lv, 0, Localizer::Translate("时间"), Scale(155, dpi));
            AddListViewColumn(st->lv, 1, Localizer::Translate("事件"), Scale(105, dpi));
            AddListViewColumn(st->lv, 2, Localizer::Translate("房间号"), Scale(80, dpi));
            AddListViewColumn(st->lv, 3, Localizer::Translate("会话"), Scale(220, dpi));
            AddListViewColumn(st->lv, 4, Localizer::Translate("路径 / 说明"), Scale(340, dpi));

            for (size_t i = 0; i < st->events.size(); ++i) {
                const auto& e = st->events[i];
                InsertListViewRow(st->lv, static_cast<int>(i), {
                    FormatLocalTime(e.timeUnix, "%Y-%m-%d %H:%M:%S"),
                    e.kind,
                    std::to_string(e.roomId),
                    e.sessionId,
                    e.path.value_or("")
                });
            }

            st->btnMerge = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("合并所选片段").c_str(),
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 120, 28, hwnd, reinterpret_cast<HMENU>(IDC_MERGE), hi, nullptr);
            st->lblHint = CreateWindowExW(0, L"STATIC", Localizer::TranslateW("按住 Ctrl 或 Shift 选择同一房间的多个已关闭片段进行无损合并。").c_str(),
                                          WS_CHILD | WS_VISIBLE, 0, 0, 400, 22, hwnd, nullptr, hi, nullptr);
            st->lblStatus = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 500, 22, hwnd, nullptr, hi, nullptr);

            SetFontAllChildren(hwnd, st->fonts.regular);
            LayoutEvents(st);
            return 0;
        }
        case WM_SIZE:
            LayoutEvents(st);
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_COMMAND: {
            if (LOWORD(wParam) == IDC_MERGE && HIWORD(wParam) == BN_CLICKED) {
                std::vector<std::string> files;
                std::set<int> rooms;
                int idx = ListView_GetNextItem(st->lv, -1, LVNI_SELECTED);
                while (idx >= 0) {
                    if (idx < static_cast<int>(st->events.size())) {
                        const auto& ev = st->events[idx];
                        if ((ev.kind == "file" || ev.kind == "cloud-backfill-file" || ev.kind == "cloud-replay-file") &&
                            ev.path && !Trim(*ev.path).empty()) {
                            files.push_back(*ev.path);
                            rooms.insert(ev.roomId);
                        }
                    }
                    idx = ListView_GetNextItem(st->lv, idx, LVNI_SELECTED);
                }
                if (files.size() < 2) {
                    SetTextUtf8(st->lblStatus, Localizer::Translate("至少选择两个录制片段。"));
                    return 0;
                }
                if (rooms.size() > 1) {
                    SetTextUtf8(st->lblStatus, Localizer::Translate("请选择同一房间的录制片段。"));
                    return 0;
                }
                auto firstDir = PathToUtf8(std::filesystem::absolute(PathFromUtf8(files[0])).parent_path());
                auto dest = PickSaveFileDialog(hwnd, Localizer::Translate("保存合并文件"), firstDir, "merged.mkv", {{"MKV", "*.mkv"}}, "mkv");
                if (!dest) return 0;

                EnableWindow(st->btnMerge, FALSE);
                SetTextUtf8(st->lblStatus, Localizer::Translate("正在合并录制片段…"));
                std::string destStr = *dest;
                std::thread([st, files, destStr] {
                    try {
                        LiveMerge::Merge(files, PathFromUtf8(destStr));
                        PostUiTask(st->hwnd, [st, destStr] {
                            EnableWindow(st->btnMerge, TRUE);
                            SetTextUtf8(st->lblStatus, Localizer::Translate("合并完成：") + destStr);
                        });
                    } catch (const std::exception& ex) {
                        std::string err = ex.what();
                        PostUiTask(st->hwnd, [st, err] {
                            EnableWindow(st->btnMerge, TRUE);
                            SetTextUtf8(st->lblStatus, Localizer::Dynamic("合并失败，原始片段已保留：" + err));
                        });
                    }
                }).detach();
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            delete st;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void ShowLiveEventsWindow(AppContext& ctx, HWND owner, std::vector<LiveEvent> events) {
    RegisterClassOnce(ctx.hInstance, kLiveEventsClass, LiveEventsWndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetWindowDpiSafe(owner);
    int w = Scale(950, dpi);
    int h = Scale(560, dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    auto* st = new LiveEventsState();
    st->ctx = &ctx;
    st->events = std::move(events);
    CreateWindowExW(0, kLiveEventsClass, Localizer::TranslateW("录制记录").c_str(),
                    WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y, w, h, owner, nullptr, ctx.hInstance, st);
}

} // namespace bili::ui
