#include "core/app_settings.hpp"
#include "core/localizer.hpp"
#include "core/media_download.hpp"
#include "core/single_instance.hpp"
#include "core/utf8.hpp"
#include "ui/app_context.hpp"
#include "ui/dpi_theme.hpp"
#include "ui/main_window.hpp"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <memory>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bili::ui::InitCommonControlsV6();

    try {
        bili::Localizer::Apply(bili::AppSettings::LoadLanguage());
    } catch (...) {
        bili::Localizer::Apply("zh-CN");
    }

    std::unique_ptr<bili::SingleInstance> instance;
    try {
        instance = std::make_unique<bili::SingleInstance>();
        if (!instance->IsPrimary()) {
            if (!instance->NotifyPrimary(3000)) {
                bili::ui::ShowInfoDialog(nullptr, "BiliDesktop",
                    bili::Localizer::Translate("程序已在运行，但无法唤醒现有窗口。请稍后重试，或从托盘退出后重新启动。"));
            }
            CoUninitialize();
            return 0;
        }
    } catch (const std::exception& ex) {
        bili::ui::ShowInfoDialog(nullptr, "BiliDesktop",
            bili::Localizer::Translate("无法检查程序是否已运行：") + ex.what(), true);
        CoUninitialize();
        return 1;
    }

    bool startBackground = false;
    if (lpCmdLine) {
        std::wstring args(lpCmdLine);
        if (args.find(L"--background") != std::wstring::npos) startBackground = true;
    }

    bili::AppContext ctx;
    ctx.hInstance = hInstance;
    try {
        ctx.settings = bili::AppSettings::LoadAll();
        ctx.api.SetUserAgent(ctx.settings.userAgent);
        bili::MediaDownload::Configure(ctx.settings.transfer);
    } catch (...) {}

    bili::ui::MainWindow mainWindow(ctx);
    HWND mainHwnd = mainWindow.Create(startBackground);
    if (!mainHwnd) {
        CoUninitialize();
        return 1;
    }

    instance->StartListening([mainHwnd] {
        PostMessageW(mainHwnd, bili::ui::WM_APP_ACTIVATE_INSTANCE, 0, 0);
    });

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        HWND active = GetActiveWindow();
        if (active && IsDialogMessageW(active, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    instance->Stop();
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
