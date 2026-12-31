#pragma once

#include "core/live_engine.hpp"
#include "ui/app_context.hpp"
#include <windows.h>
#include <string>

namespace bili::ui {

void ShowLiveReplayWindow(AppContext& ctx, HWND owner, const LiveRoomState& room);

} // namespace bili::ui
