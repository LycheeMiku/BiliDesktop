#include "ui/live_replay_window.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"
#include "ui/listview_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>

namespace bili::ui {

namespace {

constexpr const wchar_t* kLiveReplayClass = L"BiliDesktopLiveReplayWindow";
enum {
    IDC_REPLAY_LV = 3401,
    IDC_REPLAY_REFRESH,
    IDC_REPLAY_DL,
    IDC_REPLAY_DL_MP4,
    IDC_REPLAY_OPEN_DIR,
};

std::string FormatDurationHms(int64_t seconds) {
    if (seconds <= 0) return "—";
    int64_t h = seconds / 3600;
    int64_t m = (seconds % 3600) / 60;
    int64_t s = seconds % 60;
    char buf[32]{};
    if (h > 0) std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", static_cast<long long>(h), static_cast<long long>(m), static_cast<long long>(s));
    else std::snprintf(buf, sizeof(buf), "%02lld:%02lld", static_cast<long long>(m), static_cast<long long>(s));
    return buf;
}

std::string FormatReplayStatus(const LiveReplayEntry& e) {
    if (e.alarmCode < 0 && !e.alarmMessage.empty()) return e.alarmMessage;
    if (e.replayStatus == 30) return Localizer::Translate("可合成 / 切片");
    if (e.replayStatus == -30) return Localizer::Translate("回放合成失败");
    if (e.isOwnRoom) return Localizer::Translate("可用");
    return Localizer::Translate("可用");
}

struct LiveReplayState {
    AppContext* ctx = nullptr;
    HWND hwnd = nullptr;
    UiFonts fonts;
    LiveRoomState room;
    std::vector<LiveReplayEntry> entries;

    HWND lv = nullptr;
    HWND btnRefresh = nullptr;
    HWND btnDownload = nullptr;
    HWND btnDownloadMp4 = nullptr;
    HWND btnOpenDir = nullptr;
    HWND lblStatus = nullptr;

    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
    std::atomic<bool> busy{false};
};

void UpdateReplayButtons(LiveReplayState* st) {
    bool isBusy = st->busy.load();
    int sel = GetSelectedIndex(st->lv);
    bool hasSel = (sel >= 0 && sel < static_cast<int>(st->entries.size()));
    bool ownSel = hasSel && st->entries[sel].isOwnRoom;
    EnableWindow(st->btnRefresh, !isBusy);
    EnableWindow(st->btnDownload, !isBusy && hasSel);
    EnableWindow(st->btnDownloadMp4, !isBusy && ownSel);
}

void LayoutReplay(LiveReplayState* st) {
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
    int x = pad;
    int gap = Scale(8, dpi);
    for (HWND b : {st->btnRefresh, st->btnDownload, st->btnDownloadMp4, st->btnOpenDir}) {
        int bw = MeasureButtonWidth(b, dpi, 96);
        MoveWindow(b, x, y, bw, rowH, TRUE);
        x += bw + gap;
    }
    y += rowH + Scale(8, dpi);
    MoveWindow(st->lblStatus, pad, y, innerW, statusH, TRUE);
}

void PopulateReplayList(LiveReplayState* st) {
    ListView_DeleteAllItems(st->lv);
    for (size_t i = 0; i < st->entries.size(); ++i) {
        const auto& e = st->entries[i];
        std::string startStr = e.startTime > 0 ? FormatLocalTime(e.startTime, "%Y-%m-%d %H:%M") : "—";
        std::string srcStr = Localizer::Translate(e.isOwnRoom ? "本人直播间" : "授权主播");
        InsertListViewRow(st->lv, static_cast<int>(i), {
            startStr,
            FormatDurationHms(e.durationSec),
            e.title,
            srcStr,
            FormatReplayStatus(e),
        });
    }
    if (!st->entries.empty()) {
        ListView_SetItemState(st->lv, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    UpdateReplayButtons(st);
}

void StartLoadReplays(LiveReplayState* st) {
    if (!st->ctx->liveEngine || st->busy.exchange(true)) return;
    UpdateReplayButtons(st);
    SetTextUtf8(st->lblStatus, Localizer::Translate("正在读取云端回放…"));

    auto alive = st->alive;
    auto cancel = st->cancel;
    auto* engine = st->ctx->liveEngine.get();
    std::string roomUuid = st->room.id;
    HWND hwnd = st->hwnd;

    std::thread([st, alive, cancel, engine, roomUuid, hwnd] {
        LiveReplayListResult res;
        std::string err;
        try {
            res = engine->ListRoomCloudReplays(roomUuid, 3, cancel.get());
        } catch (const std::exception& ex) {
            err = ex.what();
        }
        if (!alive->load()) return;
        PostUiTask(hwnd, [st, alive, res = std::move(res), err = std::move(err)]() mutable {
            if (!alive->load()) return;
            st->busy.store(false);
            if (!err.empty()) {
                SetTextUtf8(st->lblStatus, Localizer::Dynamic(err));
                UpdateReplayButtons(st);
                return;
            }
            st->entries = std::move(res.entries);
            PopulateReplayList(st);
            if (res.status == LiveReplayAuthStatus::NotLoggedIn) {
                SetTextUtf8(st->lblStatus, Localizer::Translate("未登录 B 站账号，无法读取云端回放。"));
            } else if (res.status == LiveReplayAuthStatus::NoPermission) {
                SetTextUtf8(st->lblStatus, Localizer::Translate("当前账号无权访问该主播的云端回放。"));
            } else if (res.status != LiveReplayAuthStatus::Ok) {
                SetTextUtf8(st->lblStatus, Localizer::Dynamic(res.message.empty() ? ("API " + std::to_string(res.apiCode)) : res.message));
            } else if (st->entries.empty()) {
                SetTextUtf8(st->lblStatus, Localizer::Translate("暂无云端回放记录。"));
            } else {
                SetTextUtf8(st->lblStatus, "");
            }
        });
    }).detach();
}

void StartDownloadSelected(LiveReplayState* st, bool forceFullMp4) {
    if (!st->ctx->liveEngine) return;
    int sel = GetSelectedIndex(st->lv);
    if (sel < 0 || sel >= static_cast<int>(st->entries.size())) {
        SetTextUtf8(st->lblStatus, Localizer::Translate("请选择一条回放记录。"));
        return;
    }
    LiveReplayEntry entry = st->entries[sel];
    if (forceFullMp4 && !entry.isOwnRoom) {
        SetTextUtf8(st->lblStatus, Localizer::Translate("仅本人直播间支持合成下载完整 MP4。"));
        return;
    }
    if (st->busy.exchange(true)) return;
    UpdateReplayButtons(st);
    SetTextUtf8(st->lblStatus, Localizer::Translate(forceFullMp4 ? "云端合成中…" : "下载云补录…"));

    auto alive = st->alive;
    auto cancel = st->cancel;
    auto* engine = st->ctx->liveEngine.get();
    std::string roomUuid = st->room.id;
    HWND hwnd = st->hwnd;

    std::thread([st, alive, cancel, engine, roomUuid, hwnd, entry = std::move(entry), forceFullMp4] {
        std::vector<std::filesystem::path> saved;
        std::string err;
        try {
            saved = engine->DownloadCloudReplay(
                roomUuid,
                entry,
                forceFullMp4,
                [alive, hwnd](const LiveReplayDownloadProgress& p) {
                    if (!alive->load()) return;
                    std::string text;
                    if (p.phase == "synthesizing") {
                        text = Localizer::Translate("云端合成中…");
                    } else if (p.phase == "slice" && p.totalSegments > 0) {
                        int pct = std::clamp((p.downloadedSegments * 100) / p.totalSegments, 0, 100);
                        double mb = static_cast<double>(p.downloadedBytes) / 1048576.0;
                        char buf[96]{};
                        std::snprintf(buf, sizeof(buf), "%d%% (%.1f MB)", pct, mb);
                        text = Localizer::Translate("下载云补录…") + " " + buf;
                    } else if (p.phase == "downloading" && p.totalBytes > 0) {
                        int pct = static_cast<int>(std::clamp<uint64_t>((p.downloadedBytes * 100) / p.totalBytes, 0, 100));
                        double mb = static_cast<double>(p.downloadedBytes) / 1048576.0;
                        char buf[96]{};
                        std::snprintf(buf, sizeof(buf), "%d%% (%.1f MB)", pct, mb);
                        text = Localizer::Translate("下载中") + " " + buf;
                    } else {
                        text = Localizer::Translate("下载中");
                    }
                    PostUiTask(hwnd, [alive, hwnd, text = std::move(text)] {
                        if (!alive->load()) return;
                        auto* s = reinterpret_cast<LiveReplayState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
                        if (s && s->lblStatus) SetTextUtf8(s->lblStatus, text);
                    });
                },
                cancel.get());
        } catch (const std::exception& ex) {
            err = ex.what();
        }
        if (!alive->load()) return;
        PostUiTask(hwnd, [st, alive, saved = std::move(saved), err = std::move(err)] {
            if (!alive->load()) return;
            st->busy.store(false);
            UpdateReplayButtons(st);
            if (!err.empty()) {
                SetTextUtf8(st->lblStatus, Localizer::Translate("下载失败：") + Localizer::Dynamic(err));
            } else if (!saved.empty()) {
                SetTextUtf8(st->lblStatus, Localizer::Translate("下载完成：") + PathToUtf8(saved[0]));
            }
        });
    }).detach();
}

LRESULT CALLBACK LiveReplayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<LiveReplayState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<LiveReplayState*>(cs->lpCreateParams);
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

            st->lv = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                     0, 0, 600, 320, hwnd, reinterpret_cast<HMENU>(IDC_REPLAY_LV), hi, nullptr);
            SetupReportListView(st->lv, false, false);
            AddListViewColumn(st->lv, 0, Localizer::Translate("开播时间"), Scale(145, dpi));
            AddListViewColumn(st->lv, 1, Localizer::Translate("时长"), Scale(76, dpi));
            AddListViewColumn(st->lv, 2, Localizer::Translate("标题"), Scale(250, dpi));
            AddListViewColumn(st->lv, 3, Localizer::Translate("来源"), Scale(95, dpi));
            AddListViewColumn(st->lv, 4, Localizer::Translate("状态"), Scale(140, dpi));

            st->btnRefresh = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("刷新列表").c_str(),
                                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 100, 28, hwnd, reinterpret_cast<HMENU>(IDC_REPLAY_REFRESH), hi, nullptr);
            st->btnDownload = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("下载所选回放").c_str(),
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 120, 28, hwnd, reinterpret_cast<HMENU>(IDC_REPLAY_DL), hi, nullptr);
            st->btnDownloadMp4 = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("合成并下载完整 MP4").c_str(),
                                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 156, 28, hwnd, reinterpret_cast<HMENU>(IDC_REPLAY_DL_MP4), hi, nullptr);
            st->btnOpenDir = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("打开录制目录").c_str(),
                                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 116, 28, hwnd, reinterpret_cast<HMENU>(IDC_REPLAY_OPEN_DIR), hi, nullptr);
            st->lblStatus = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 500, 22, hwnd, nullptr, hi, nullptr);

            SetFontAllChildren(hwnd, st->fonts.regular);
            LayoutReplay(st);
            UpdateReplayButtons(st);
            StartLoadReplays(st);
            return 0;
        }
        case WM_SIZE:
            LayoutReplay(st);
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (nm->idFrom == IDC_REPLAY_LV && nm->code == LVN_ITEMCHANGED) {
                UpdateReplayButtons(st);
            }
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (code == BN_CLICKED) {
                if (id == IDC_REPLAY_REFRESH) StartLoadReplays(st);
                else if (id == IDC_REPLAY_DL) StartDownloadSelected(st, false);
                else if (id == IDC_REPLAY_DL_MP4) StartDownloadSelected(st, true);
                else if (id == IDC_REPLAY_OPEN_DIR && st->ctx->liveEngine) {
                    auto p = st->ctx->liveEngine->DirectoryPath();
                    if (std::filesystem::exists(PathFromUtf8(p))) OpenPathInExplorer(p, false);
                }
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            st->alive->store(false);
            st->cancel->store(true);
            delete st;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void ShowLiveReplayWindow(AppContext& ctx, HWND owner, const LiveRoomState& room) {
    RegisterClassOnce(ctx.hInstance, kLiveReplayClass, LiveReplayWndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetWindowDpiSafe(owner);
    int w = Scale(800, dpi);
    int h = Scale(500, dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    auto* st = new LiveReplayState();
    st->ctx = &ctx;
    st->room = room;
    std::string title = Localizer::Translate("云端回放") + " · " + std::to_string(room.roomId) +
                        (room.name.empty() ? "" : (" (" + room.name + ")"));
    CreateWindowExW(0, kLiveReplayClass, ToWide(title).c_str(),
                    WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y, w, h, owner, nullptr, ctx.hInstance, st);
}

} // namespace bili::ui
