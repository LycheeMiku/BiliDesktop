#pragma once

#include "core/app_settings.hpp"
#include "core/backup_engine.hpp"
#include "core/backup_store.hpp"
#include "core/bili_api.hpp"
#include "core/download_queue.hpp"
#include "core/keyword_engine.hpp"
#include "core/live_engine.hpp"
#include <windows.h>
#include <functional>
#include <memory>
#include <string>

namespace bili {

struct AppContext {
    HINSTANCE hInstance = nullptr;
    HWND mainHwnd = nullptr;
    BiliApi api;
    AppSettingsData settings;
    std::unique_ptr<BackupStore> backupStore;
    DownloadQueue& queue = DownloadQueue::Shared();
    std::unique_ptr<BackupEngine> backupEngine;
    std::unique_ptr<KeywordEngine> keywordEngine;
    std::unique_ptr<LiveEngine> liveEngine;
    std::string liveUnavailableReason;

    // Cross-tab navigation & shared window triggers
    std::function<void()> openDownloadQueue;
    std::function<void(const std::string& bvid)> openVideoInParse;
    std::function<void(int64_t mid, const std::string& name)> openUploader;
    std::function<void()> showAbout;
    std::function<void()> refreshAfterSettingsChange;
    std::function<void()> refreshAfterAccountChange;
    std::function<void(const std::string& msg)> setMainStatus;
    std::function<void(HWND exclusiveHwnd)> beginExclusive;
    std::function<void(HWND exclusiveHwnd)> endExclusive;
    std::function<std::optional<int64_t>()> currentAccountMid;
};

} // namespace bili
