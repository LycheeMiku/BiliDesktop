#include "ui/update_window.hpp"
#include "core/app_settings.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"

namespace bili::ui {

namespace {

constexpr const wchar_t* kUpdateClass = L"BiliDesktopUpdateWindow";
enum { IDC_LATER = 3201, IDC_GITHUB, IDC_ALT };

struct UpdateState {
    AppContext* ctx = nullptr;
    AvailableRelease release;
    HWND hwnd = nullptr;
    UiFonts fonts;
    HWND lblHeading = nullptr;
    HWND lblInfo = nullptr;
    HWND lblNotes = nullptr;
    HWND editNotes = nullptr;
    HWND btnLater = nullptr;
    HWND btnGithub = nullptr;
    HWND btnAlt = nullptr;
    HWND lblStatus = nullptr;
};

void LayoutUpdate(UpdateState* st) {
    UINT dpi = GetWindowDpiSafe(st->hwnd);
    RECT rc{};
    GetClientRect(st->hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int pad = Scale(18, dpi);
    int innerW = std::max(100, w - pad * 2);
    int y = pad;

    MoveWindow(st->lblHeading, pad, y, innerW, Scale(28, dpi), TRUE); y += Scale(34, dpi);
    MoveWindow(st->lblInfo, pad, y, innerW, Scale(60, dpi), TRUE); y += Scale(64, dpi);
    MoveWindow(st->lblNotes, pad, y, innerW, Scale(20, dpi), TRUE); y += Scale(24, dpi);

    int btnH = Scale(28, dpi);
    int statusH = Scale(22, dpi);
    int notesH = std::max(Scale(80, dpi), h - y - btnH - statusH - pad - Scale(20, dpi));
    MoveWindow(st->editNotes, pad, y, innerW, notesH, TRUE); y += notesH + Scale(10, dpi);

    int x = pad;
    MoveWindow(st->btnLater, x, y, Scale(100, dpi), btnH, TRUE); x += Scale(108, dpi);
    MoveWindow(st->btnGithub, x, y, Scale(150, dpi), btnH, TRUE); x += Scale(158, dpi);
    MoveWindow(st->btnAlt, x, y, Scale(120, dpi), btnH, TRUE); y += btnH + Scale(8, dpi);
    MoveWindow(st->lblStatus, pad, y, innerW, statusH, TRUE);
}

LRESULT CALLBACK UpdateWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<UpdateState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<UpdateState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = GetWindowDpiSafe(hwnd);
            st->fonts.CreateForDpi(dpi);
            HINSTANCE hi = st->ctx->hInstance;

            st->lblHeading = CreateWindowExW(0, L"STATIC", Localizer::TranslateW("发现新版本").c_str(), WS_CHILD | WS_VISIBLE, 0, 0, 300, 28, hwnd, nullptr, hi, nullptr);
            std::string info = Localizer::Translate("当前版本") + ": " + kAppVersion + "\n" +
                               Localizer::Translate("新版本") + ": " + st->release.version + "\n" +
                               Localizer::Translate("发布日期") + ": " + FormatLocalTime(st->release.publishedUnix);
            st->lblInfo = CreateWindowExW(0, L"STATIC", ToWide(info).c_str(), WS_CHILD | WS_VISIBLE, 0, 0, 300, 60, hwnd, nullptr, hi, nullptr);
            st->lblNotes = CreateWindowExW(0, L"STATIC", Localizer::TranslateW("发布说明").c_str(), WS_CHILD | WS_VISIBLE, 0, 0, 300, 20, hwnd, nullptr, hi, nullptr);
            std::string notes = Trim(st->release.notes).empty() ? Localizer::Translate("未提供发布说明。") : ReplaceAll(st->release.notes, "\n", "\r\n");
            st->editNotes = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", ToWide(notes).c_str(),
                                            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL,
                                            0, 0, 400, 180, hwnd, nullptr, hi, nullptr);
            st->btnLater = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("暂不更新").c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 100, 28, hwnd, reinterpret_cast<HMENU>(IDC_LATER), hi, nullptr);
            st->btnGithub = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("前往 GitHub Release").c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 150, 28, hwnd, reinterpret_cast<HMENU>(IDC_GITHUB), hi, nullptr);
            st->btnAlt = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("备用下载").c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 120, 28, hwnd, reinterpret_cast<HMENU>(IDC_ALT), hi, nullptr);
            st->lblStatus = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 400, 20, hwnd, nullptr, hi, nullptr);

            SetFontAllChildren(hwnd, st->fonts.regular);
            SendMessageW(st->lblHeading, WM_SETFONT, reinterpret_cast<WPARAM>(st->fonts.subtitle), TRUE);
            SendMessageW(st->lblNotes, WM_SETFONT, reinterpret_cast<WPARAM>(st->fonts.bold), TRUE);
            LayoutUpdate(st);
            return 0;
        }
        case WM_SIZE:
            LayoutUpdate(st);
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            if (id == IDC_LATER) DestroyWindow(hwnd);
            else if (id == IDC_GITHUB) {
                try { OpenUrlInBrowser(st->release.GithubUrl()); }
                catch (const std::exception& ex) { SetTextUtf8(st->lblStatus, Localizer::Translate("无法打开链接：") + ex.what()); }
            } else if (id == IDC_ALT) {
                try { OpenUrlInBrowser(AvailableRelease::AlternateUrl()); }
                catch (const std::exception& ex) { SetTextUtf8(st->lblStatus, Localizer::Translate("无法打开链接：") + ex.what()); }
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

void ShowUpdateWindow(AppContext& ctx, HWND owner, const AvailableRelease& release) {
    RegisterClassOnce(ctx.hInstance, kUpdateClass, UpdateWndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetWindowDpiSafe(owner);
    int w = Scale(600, dpi);
    int h = Scale(480, dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    auto* st = new UpdateState{&ctx, release};
    CreateWindowExW(0, kUpdateClass, Localizer::TranslateW("更新可用").c_str(),
                    WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y, w, h, owner, nullptr, ctx.hInstance, st);
}

} // namespace bili::ui
