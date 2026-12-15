#pragma once

#include "core/update_checker.hpp"
#include "ui/app_context.hpp"
#include <windows.h>

namespace bili::ui {

void ShowUpdateWindow(AppContext& ctx, HWND owner, const AvailableRelease& release);

} // namespace bili::ui
