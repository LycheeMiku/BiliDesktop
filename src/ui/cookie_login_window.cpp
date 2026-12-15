#include "ui/cookie_login_window.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"

namespace bili::ui {

namespace {

constexpr const wchar_t* kCookieClass = L"BiliDesktopCookieLogin";
enum { IDC_COOKIE_EDIT = 3101, IDC_OK = IDOK, IDC_CANCEL = IDCANCEL };

struct CookieDialogState {
    AppContext* ctx = nullptr;
    HWND hwnd = nullptr;
    HWND edit = nullptr;
    HWND btnOk = nullptr;
    HWND btnCancel = nullptr;
    UiFonts fonts;
    bool done = false;
    bool accepted = false;
    std::string result;
};

LRESULT CALLBACK CookieWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<CookieDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<CookieDialogState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = GetWindowDpiSafe(hwnd);
            st->fonts.CreateForDpi(dpi);
            HINSTANCE hi = st->ctx->hInstance;
            int pad = Scale(16, dpi);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            int w = rc.right - rc.left - pad * 2;

            HWND lbl = CreateWindowExW(0, L"STATIC", L"Cookie", WS_CHILD | WS_VISIBLE, pad, pad, w, Scale(20, dpi), hwnd, nullptr, hi, nullptr);
            st->edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD,
                                       pad, pad + Scale(24, dpi), w, Scale(26, dpi), hwnd, reinterpret_cast<HMENU>(IDC_COOKIE_EDIT), hi, nullptr);
            int bw = Scale(90, dpi);
            int bh = Scale(28, dpi);
            int by = pad + Scale(62, dpi);
            st->btnOk = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("登录").c_str(),
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON | WS_DISABLED,
                                        pad + w - bw * 2 - Scale(8, dpi), by, bw, bh, hwnd, reinterpret_cast<HMENU>(IDC_OK), hi, nullptr);
            st->btnCancel = CreateWindowExW(0, L"BUTTON", Localizer::TranslateW("取消").c_str(),
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                            pad + w - bw, by, bw, bh, hwnd, reinterpret_cast<HMENU>(IDC_CANCEL), hi, nullptr);
            SetFontAllChildren(hwnd, st->fonts.regular);
            SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(st->fonts.regular), TRUE);
            SetFocus(st->edit);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_COOKIE_EDIT && code == EN_CHANGE) {
                bool ok = !Trim(GetTextUtf8(st->edit)).empty();
                EnableWindow(st->btnOk, ok ? TRUE : FALSE);
            } else if (id == IDC_OK) {
                std::string val = Trim(GetTextUtf8(st->edit));
                if (!val.empty()) {
                    st->result = val;
                    st->accepted = true;
                    st->done = true;
                }
            } else if (id == IDC_CANCEL) {
                st->accepted = false;
                st->done = true;
            }
            return 0;
        }
        case WM_CLOSE:
            st->accepted = false;
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

std::optional<std::string> ShowCookieLoginDialog(AppContext& ctx, HWND owner) {
    RegisterClassOnce(ctx.hInstance, kCookieClass, CookieWndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetWindowDpiSafe(owner);
    int w = Scale(490, dpi);
    int h = Scale(155, dpi);
    RECT ownerRc{};
    GetWindowRect(owner, &ownerRc);
    int x = ownerRc.left + ((ownerRc.right - ownerRc.left) - w) / 2;
    int y = ownerRc.top + ((ownerRc.bottom - ownerRc.top) - h) / 2;

    CookieDialogState st;
    st.ctx = &ctx;

    EnableWindow(owner, FALSE);
    HWND hwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kCookieClass,
        Localizer::TranslateW("手动输入 Cookie 登录").c_str(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        owner, nullptr, ctx.hInstance, &st);

    MSG msg{};
    while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(hwnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(owner, TRUE);
    DestroyWindow(hwnd);
    SetForegroundWindow(owner);
    if (st.accepted) return st.result;
    return std::nullopt;
}

} // namespace bili::ui
