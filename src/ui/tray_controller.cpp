#include "ui/tray_controller.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"
#include "resource.h"

#include <shellapi.h>

namespace bili::ui {

TrayController::~TrayController() {
    RemoveIcon();
}

void TrayController::Enter(HWND mainHwnd, const std::vector<HWND>& otherWindows,
                           std::function<void()> onOpen, std::function<void()> onAbout, std::function<void()> onExit) {
    mainHwnd_ = mainHwnd;
    onOpen_ = std::move(onOpen);
    onAbout_ = std::move(onAbout);
    onExit_ = std::move(onExit);

    if (!active_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = mainHwnd_;
        nid.uID = 1;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY;
        nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wcscpy_s(nid.szTip, L"BiliDesktop");
        if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
            throw std::runtime_error("无法创建系统托盘图标。");
        }
        active_ = true;
    }

    hiddenWindows_.clear();
    for (HWND w : otherWindows) {
        if (w && w != mainHwnd_ && IsWindow(w) && IsWindowVisible(w)) {
            hiddenWindows_.push_back(w);
            ShowWindow(w, SW_HIDE);
        }
    }
    ShowWindow(mainHwnd_, SW_HIDE);
}

void TrayController::Restore() {
    if (mainHwnd_ && IsWindow(mainHwnd_)) {
        ShowWindow(mainHwnd_, SW_SHOW);
        if (IsIconic(mainHwnd_)) ShowWindow(mainHwnd_, SW_RESTORE);
        for (HWND w : hiddenWindows_) {
            if (w && IsWindow(w)) ShowWindow(w, SW_SHOW);
        }
        hiddenWindows_.clear();
        SetForegroundWindow(mainHwnd_);
    }
    RemoveIcon();
}

void TrayController::RemoveIcon() {
    if (!active_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = mainHwnd_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    active_ = false;
}

void TrayController::HandleTrayMessage(WPARAM, LPARAM lParam) {
    UINT ev = LOWORD(lParam);
    if (ev == WM_LBUTTONDBLCLK) {
        if (onOpen_) onOpen_();
        else Restore();
    } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, IDM_TRAY_OPEN, Localizer::TranslateW("打开主窗口").c_str());
        AppendMenuW(menu, MF_STRING, IDM_TRAY_ABOUT, Localizer::TranslateW("关于").c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, Localizer::TranslateW("退出程序").c_str());
        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(mainHwnd_);
        TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, mainHwnd_, nullptr);
        PostMessageW(mainHwnd_, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }
}

void TrayController::HandleCommand(UINT cmdId) {
    if (cmdId == IDM_TRAY_OPEN) {
        if (onOpen_) onOpen_();
        else Restore();
    } else if (cmdId == IDM_TRAY_ABOUT) {
        if (onAbout_) onAbout_();
    } else if (cmdId == IDM_TRAY_EXIT) {
        Restore();
        if (onExit_) onExit_();
    }
}

} // namespace bili::ui
