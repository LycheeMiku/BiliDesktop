#pragma once

#include "core/credential_store.hpp"
#include "core/update_checker.hpp"
#include "ui/app_context.hpp"
#include "ui/download_queue_window.hpp"
#include "ui/dpi_theme.hpp"
#include "ui/favorites_tab.hpp"
#include "ui/keyword_tab.hpp"
#include "ui/live_tab.hpp"
#include "ui/parse_tab.hpp"
#include "ui/search_tab.hpp"
#include "ui/tray_controller.hpp"
#include "ui/uploader_tab.hpp"
#include <windows.h>
#include <atomic>
#include <memory>
#include <optional>
#include <string>

namespace bili::ui {

class MainWindow {
public:
    explicit MainWindow(AppContext& ctx);
    ~MainWindow();

    HWND Create(bool startInBackground);
    HWND Hwnd() const { return hwnd_; }
    void ActivateFromAnotherInstance();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void Layout();
    void SwitchTab(int index);
    void RefreshLabels();
    void UpdateAccountUi();
    void LoadSavedAccountsOnStartup();
    void VerifyCurrentLogin(bool silentIfEmpty = false);
    void AddAccountWithCookie(const std::string& cookie, std::optional<int64_t> expiresUnix);
    void ShowAddAccountMenu();
    void SwitchSelectedAccount();
    void RemoveSelectedAccount();
    void LogoutCurrentAccount();
    void CheckForUpdates(bool userInitiated);
    void RequestExitApplication();
    void EnterBackgroundTray();
    void BeginExclusive(HWND exclusiveHwnd);
    void EndExclusive(HWND exclusiveHwnd);

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    UiFonts fonts_;
    UINT dpi_ = 96;

    // Header
    HWND lblAppTitle_ = nullptr;
    HWND btnQueue_ = nullptr;
    HWND btnSettings_ = nullptr;

    // Collapsible Account section
    HWND btnAccountToggle_ = nullptr;
    HWND lblLoginStatus_ = nullptr;
    bool accountExpanded_ = false;
    HWND btnAddAccount_ = nullptr; // BS_SPLITBUTTON (ComCtl32 v6)
    HWND btnVerifyLogin_ = nullptr;
    HWND btnLogout_ = nullptr;
    HWND lblSavedAccounts_ = nullptr;
    HWND cbSavedAccounts_ = nullptr;
    HWND btnSwitchAccount_ = nullptr;
    HWND btnRemoveAccount_ = nullptr;
    HWND lblAccountNotice_ = nullptr;

    // Main TabControl + 6 child tabs
    HWND tabControl_ = nullptr;
    int activeTab_ = 0;
    std::unique_ptr<ParseTab> parseTab_;
    std::unique_ptr<SearchTab> searchTab_;
    std::unique_ptr<UploaderTab> uploaderTab_;
    std::unique_ptr<FavoritesTab> favoritesTab_;
    std::unique_ptr<KeywordTab> keywordTab_;
    std::unique_ptr<LiveTab> liveTab_;

    // Bottom bar
    HWND lblStatus_ = nullptr;
    HWND btnUpdate_ = nullptr;
    HWND btnAbout_ = nullptr;

    // Secondary windows & tray
    std::unique_ptr<DownloadQueueWindow> queueWindow_;
    TrayController tray_;
    HWND exclusiveHwnd_ = nullptr;

    // Account & Update state
    SavedBiliAccounts savedAccounts_;
    std::optional<int64_t> activeExpiresUnix_;
    std::optional<AvailableRelease> availableRelease_;
    bool updateCheckFailed_ = false;
    std::string promptedReleaseVersion_;
    std::string lastUserAgent_;
    bool forceExit_ = false;
    int langListenerId_ = 0;
    std::atomic<bool> stopping_{false};
};

} // namespace bili::ui
