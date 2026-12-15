#pragma once

#include "ui/app_context.hpp"
#include <windows.h>
#include <optional>
#include <string>

namespace bili::ui {

std::optional<std::string> ShowCookieLoginDialog(AppContext& ctx, HWND owner);

} // namespace bili::ui
