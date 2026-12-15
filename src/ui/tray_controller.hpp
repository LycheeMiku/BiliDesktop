#pragma once

#include <windows.h>
#include <functional>
#include <vector>

namespace bili::ui {

class TrayController {
public:
    TrayController() = default;
    ~TrayController();

    bool IsActive() const { return active_; }
    void Enter(HWND mainHwnd, const std::vector<HWND>& otherWindows,
               std::function<void()> onOpen, std::function<void()> onAbout, std::function<void()> onExit);
    void Restore();
    void RemoveIcon();
    void HandleTrayMessage(WPARAM wParam, LPARAM lParam);
    void HandleCommand(UINT cmdId);

private:
    HWND mainHwnd_ = nullptr;
    bool active_ = false;
    std::vector<HWND> hiddenWindows_;
    std::function<void()> onOpen_;
    std::function<void()> onAbout_;
    std::function<void()> onExit_;
};

} // namespace bili::ui
