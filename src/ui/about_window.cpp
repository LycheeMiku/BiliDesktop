#include "ui/about_window.hpp"
#include "core/app_settings.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"

#include <commctrl.h>

namespace bili::ui {

namespace {

constexpr const wchar_t* kAboutClass = L"BiliDesktopAboutWindow";

struct AboutState {
    AppContext* ctx = nullptr;
    HWND hwnd = nullptr;
    UiFonts fonts;
    HWND lblLinkStatus = nullptr;
};

LRESULT CALLBACK AboutWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<AboutState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<AboutState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_CREATE: {
            UINT dpi = GetWindowDpiSafe(hwnd);
            st->fonts.CreateForDpi(dpi);
            HINSTANCE hi = st->ctx->hInstance;

            int pad = Scale(20, dpi);
            int w = Scale(620, dpi);
            int y = pad;

            auto makeStatic = [&](const std::string& txt, HFONT f, int h) {
                HWND ctrl = CreateWindowExW(0, L"STATIC", ToWide(txt).c_str(), WS_CHILD | WS_VISIBLE, pad, y, w, h, hwnd, nullptr, hi, nullptr);
                SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
                y += h;
                return ctrl;
            };
            auto makeLink = [&](const std::string& url) {
                std::string markup = "<a href=\"" + url + "\">" + url + "</a>";
                HWND ctrl = CreateWindowExW(0, WC_LINK, ToWide(markup).c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP, pad, y, w, Scale(22, dpi), hwnd, nullptr, hi, nullptr);
                SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(st->fonts.regular), TRUE);
                y += Scale(24, dpi);
                return ctrl;
            };

            makeStatic("BiliDesktop", st->fonts.title, Scale(30, dpi));
            makeStatic(Localizer::Translate("版本") + ": " + kAppVersion + " (Win32 Common Controls v6)", st->fonts.regular, Scale(24, dpi));
            y += Scale(8, dpi);

            makeStatic(Localizer::Translate("开发者仓库"), st->fonts.bold, Scale(20, dpi));
            makeLink("https://github.com/LycheeMiku/BiliDesktop");
            y += Scale(10, dpi);

            makeStatic(Localizer::Translate("参考项目"), st->fonts.subtitle, Scale(24, dpi));
            makeStatic(Localizer::Translate("直播录制"), st->fonts.bold, Scale(20, dpi));
            makeLink("https://github.com/BililiveRecorder/BililiveRecorder");
            y += Scale(6, dpi);

            makeStatic(Localizer::Translate("视频下载"), st->fonts.bold, Scale(20, dpi));
            makeLink("https://github.com/yaobiao131/downkyi");
            makeLink("https://github.com/leiurayer/downkyi");
            makeLink("https://github.com/QuanXplor/BilibiliDown");
            makeLink("https://github.com/firstack-it/bilidown-web");
            y += Scale(6, dpi);

            makeStatic("API", st->fonts.bold, Scale(20, dpi));
            makeLink("https://github.com/rinnein/bilibili-API-collect");
            y += Scale(8, dpi);

            st->lblLinkStatus = makeStatic("", st->fonts.regular, Scale(22, dpi));
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (nm->code == NM_CLICK || nm->code == NM_RETURN) {
                auto* nl = reinterpret_cast<NMLINK*>(lParam);
                std::string url = ToUtf8(nl->item.szUrl);
                if (!url.empty()) {
                    try { OpenUrlInBrowser(url); }
                    catch (const std::exception& ex) { SetTextUtf8(st->lblLinkStatus, Localizer::Translate("无法打开链接：") + ex.what()); }
                }
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
            break;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st->ctx->endExclusive) st->ctx->endExclusive(hwnd);
            delete st;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void ShowAboutWindow(AppContext& ctx, HWND owner) {
    RegisterClassOnce(ctx.hInstance, kAboutClass, AboutWndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetWindowDpiSafe(owner);
    int w = Scale(680, dpi);
    int h = Scale(460, dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    auto* st = new AboutState{&ctx};
    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_DLGMODALFRAME,
        kAboutClass,
        Localizer::TranslateW("关于").c_str(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        owner, nullptr, ctx.hInstance, st);
    if (hwnd && ctx.beginExclusive) ctx.beginExclusive(hwnd);
}

} // namespace bili::ui
