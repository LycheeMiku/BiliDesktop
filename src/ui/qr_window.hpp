#pragma once

#include "ui/app_context.hpp"
#include <windows.h>
#include <functional>
#include <optional>
#include <string>

namespace bili::ui {

void ShowQrLoginWindow(AppContext& ctx, HWND owner, std::function<void(const std::string& cookie, std::optional<int64_t> expiresUnix)> onSuccess);

} // namespace bili::ui
