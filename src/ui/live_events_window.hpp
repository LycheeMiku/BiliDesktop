#pragma once

#include "core/live_merge.hpp"
#include "ui/app_context.hpp"
#include <windows.h>
#include <vector>

namespace bili::ui {

void ShowLiveEventsWindow(AppContext& ctx, HWND owner, std::vector<LiveEvent> events);

} // namespace bili::ui
