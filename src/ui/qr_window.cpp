#include "ui/qr_window.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"

#include <atomic>
#include <thread>

namespace bili::ui {

namespace {

constexpr const wchar_t* kQrClass = L"BiliDesktopQrWindow";

struct QrWindowState {
    AppContext* ctx = nullptr;
    HWND hwnd = nullptr;
    HWND lblHint = nullptr;
    HWND picBox = nullptr;
    HWND lblState = nullptr;
    HBITMAP qrBmp = nullptr;
    UiFonts fonts;
    std::atomic<bool> closed{false};
    std::function<void(const std::string&, std::optional<int64_t>)> onSuccess;
};

LRESULT CALLBACK QrWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<QrWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<QrWindowState*>(cs->lpCreateParams);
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
            RECT rc{};
            GetClientRect(hwnd, &rc);
            int w = rc.right - rc.left;
            int pad = Scale(20, dpi);
            int qrDim = Scale(220, dpi);

            st->lblHint = CreateWindowExW(0, L"STATIC", Localizer::TranslateW("请使用哔哩哔哩 App 扫码登录").c_str(),
                                          WS_CHILD | WS_VISIBLE | SS_CENTER, pad, pad, w - pad * 2, Scale(22, dpi), hwnd, nullptr, hi, nullptr);
            st->picBox = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_BITMAP | SS_CENTERIMAGE,
                                         (w - qrDim) / 2, pad + Scale(32, dpi), qrDim, qrDim, hwnd, nullptr, hi, nullptr);
            st->lblState = CreateWindowExW(0, L"STATIC", Localizer::TranslateW("正在生成二维码…").c_str(),
                                           WS_CHILD | WS_VISIBLE | SS_CENTER, pad, pad + Scale(32, dpi) + qrDim + Scale(12, dpi), w - pad * 2, Scale(44, dpi), hwnd, nullptr, hi, nullptr);
            SetFontAllChildren(hwnd, st->fonts.regular);

            std::thread([st, qrDim] {
                try {
                    auto qr = st->ctx->api.CreateQrLogin();
                    if (st->closed.load()) return;
                    HBITMAP bmp = CreateQrBitmap(qr.url, qrDim);
                    PostUiTask(st->hwnd, [st, bmp] {
                        if (st->closed.load()) { if (bmp) DeleteObject(bmp); return; }
                        if (st->qrBmp) DeleteObject(st->qrBmp);
                        st->qrBmp = bmp;
                        SendMessageW(st->picBox, STM_SETIMAGE, IMAGE_BITMAP, reinterpret_cast<LPARAM>(bmp));
                        SetTextUtf8(st->lblState, Localizer::Translate("等待扫码…"));
                    });

                    while (!st->closed.load()) {
                        for (int i = 0; i < 20 && !st->closed.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        if (st->closed.load()) break;
                        auto poll = st->ctx->api.PollQrLogin(qr.key, &st->closed);
                        if (st->closed.load()) break;
                        if (poll.code == 0 && poll.cookie) {
                            std::string cookie = *poll.cookie;
                            auto exp = poll.expiresUnix;
                            PostUiTask(st->hwnd, [st, cookie, exp] {
                                if (st->closed.load()) return;
                                auto cb = st->onSuccess;
                                DestroyWindow(st->hwnd);
                                if (cb) cb(cookie, exp);
                            });
                            return;
                        } else if (poll.code == 86090) {
                            PostUiTask(st->hwnd, [st] {
                                if (!st->closed.load()) SetTextUtf8(st->lblState, Localizer::Translate("已扫码，请在手机上确认…"));
                            });
                        } else if (poll.code == 86038) {
                            PostUiTask(st->hwnd, [st] {
                                if (!st->closed.load()) SetTextUtf8(st->lblState, Localizer::Translate("二维码已过期，请关闭后重试。"));
                            });
                            return;
                        }
                    }
                } catch (const std::exception& ex) {
                    std::string err = ex.what();
                    PostUiTask(st->hwnd, [st, err] {
                        if (!st->closed.load()) SetTextUtf8(st->lblState, Localizer::Dynamic("登录失败：" + err));
                    });
                }
            }).detach();
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
            break;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            st->closed.store(true);
            if (st->qrBmp) { DeleteObject(st->qrBmp); st->qrBmp = nullptr; }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void ShowQrLoginWindow(AppContext& ctx, HWND owner, std::function<void(const std::string&, std::optional<int64_t>)> onSuccess) {
    RegisterClassOnce(ctx.hInstance, kQrClass, QrWndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetWindowDpiSafe(owner);
    int w = Scale(340, dpi);
    int h = Scale(400, dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    auto* st = new QrWindowState();
    st->ctx = &ctx;
    st->onSuccess = std::move(onSuccess);
    CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kQrClass,
        Localizer::TranslateW("扫码登录").c_str(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        owner, nullptr, ctx.hInstance, st);
}

} // namespace bili::ui
