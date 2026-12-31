#include "ui/main_window.hpp"
#include "core/localizer.hpp"
#include "core/media_download.hpp"
#include "core/utf8.hpp"
#include "ui/about_window.hpp"
#include "ui/cookie_login_window.hpp"
#include "ui/qr_window.hpp"
#include "ui/settings_window.hpp"
#include "ui/update_window.hpp"
#include "resource.h"

#include <commctrl.h>
#include <thread>

namespace bili::ui {

namespace {
constexpr const wchar_t* kMainWndClass = L"BiliDesktopMainWindow";
constexpr UINT_PTR kUpdateTimerId = 10;
enum {
    IDC_BTN_QUEUE = 101,
    IDC_BTN_SETTINGS,
    IDC_BTN_ACC_TOGGLE,
    IDC_BTN_ADD_ACC,
    IDC_BTN_VERIFY,
    IDC_BTN_LOGOUT,
    IDC_CB_ACCOUNTS,
    IDC_BTN_SWITCH_ACC,
    IDC_BTN_REMOVE_ACC,
    IDC_TAB_CTRL,
    IDC_BTN_UPDATE,
    IDC_BTN_ABOUT,
};
} // namespace

MainWindow::MainWindow(AppContext& ctx) : ctx_(ctx) {}

MainWindow::~MainWindow() {
    stopping_.store(true);
    if (langListenerId_) Localizer::RemoveListener(langListenerId_);
}

HWND MainWindow::Create(bool startInBackground) {
    RegisterClassOnce(ctx_.hInstance, kMainWndClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetDpiForSystem();
    if (dpi < 96) dpi = 96;
    int w = Scale(1050, dpi);
    int h = Scale(700, dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    hwnd_ = CreateWindowExW(
        0, kMainWndClass, L"BiliDesktop",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, w, h, nullptr, nullptr, ctx_.hInstance, this);

    if (hwnd_) {
        if (startInBackground && ctx_.settings.allowBackground) {
            EnterBackgroundTray();
        } else {
            ShowWindow(hwnd_, SW_SHOW);
            UpdateWindow(hwnd_);
        }
    }
    return hwnd_;
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
        self->ctx_.mainHwnd = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MainWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;

    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            fonts_.CreateForDpi(dpi_);
            HINSTANCE hi = ctx_.hInstance;
            lastUserAgent_ = ctx_.settings.userAgent;

            // Wire AppContext callbacks
            ctx_.openDownloadQueue = [this] {
                if (queueWindow_) queueWindow_->ShowOrActivate(hwnd_);
            };
            ctx_.openVideoInParse = [this](const std::string& bvid) {
                SwitchTab(0);
                if (parseTab_) parseTab_->ParseInput(bvid);
            };
            ctx_.openUploader = [this](int64_t mid, const std::string&) {
                SwitchTab(2);
                if (uploaderTab_) uploaderTab_->QueryUploader(std::to_string(mid));
            };
            ctx_.showAbout = [this] { ShowAboutWindow(ctx_, hwnd_); };
            ctx_.setMainStatus = [this](const std::string& s) {
                SetTextUtf8(lblStatus_, Localizer::Dynamic(s));
            };
            ctx_.beginExclusive = [this](HWND ex) { BeginExclusive(ex); };
            ctx_.endExclusive = [this](HWND ex) { EndExclusive(ex); };
            ctx_.currentAccountMid = [this] { return savedAccounts_.activeMid; };
            ctx_.refreshAfterSettingsChange = [this] {
                if (ctx_.settings.userAgent != lastUserAgent_) {
                    lastUserAgent_ = ctx_.settings.userAgent;
                    if (ctx_.liveEngine) ctx_.liveEngine->UpdateUserAgent(ctx_.settings.userAgent);
                    if (parseTab_) parseTab_->ReparseCurrent();
                }
            };

            // Top header bar
            lblAppTitle_ = CreateWindowExW(0, L"STATIC", L"BiliDesktop", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 180, 30, hwnd_, nullptr, hi, nullptr);
            btnQueue_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 100, 28, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_QUEUE), hi, nullptr);
            btnSettings_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 90, 28, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_SETTINGS), hi, nullptr);

            // Collapsible Account bar
            btnAccountToggle_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | BS_LEFT, 0, 0, 105, 24, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_ACC_TOGGLE), hi, nullptr);
            lblLoginStatus_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, 0, 500, 24, hwnd_, nullptr, hi, nullptr);

            btnAddAccount_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_SPLITBUTTON, 0, 0, 124, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_ADD_ACC), hi, nullptr);
            btnVerifyLogin_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 105, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_VERIFY), hi, nullptr);
            btnLogout_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_LOGOUT), hi, nullptr);
            lblSavedAccounts_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 96, 26, hwnd_, nullptr, hi, nullptr);
            cbSavedAccounts_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 240, 26, hwnd_, reinterpret_cast<HMENU>(IDC_CB_ACCOUNTS), hi, nullptr);
            SetupComboDropHeight(cbSavedAccounts_);
            btnSwitchAccount_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 105, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_SWITCH_ACC), hi, nullptr);
            btnRemoveAccount_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_REMOVE_ACC), hi, nullptr);
            lblAccountNotice_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 500, 20, hwnd_, nullptr, hi, nullptr);

            // SysTabControl32 (ComCtl32 v6)
            tabControl_ = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS, 0, 0, 800, 480, hwnd_, reinterpret_cast<HMENU>(IDC_TAB_CTRL), hi, nullptr);
            for (int i = 0; i < 6; ++i) {
                TCITEMW ti{};
                ti.mask = TCIF_TEXT;
                ti.pszText = const_cast<wchar_t*>(L"");
                TabCtrl_InsertItem(tabControl_, i, &ti);
            }

            // Initialize core engines
            ctx_.backupStore = std::make_unique<BackupStore>();
            ctx_.backupEngine = std::make_unique<BackupEngine>(*ctx_.backupStore, ctx_.api, ctx_.queue);
            ctx_.keywordEngine = std::make_unique<KeywordEngine>(*ctx_.backupStore, ctx_.api, ctx_.queue);
            LoadSavedAccountsOnStartup();

            try {
                ctx_.liveEngine = std::make_unique<LiveEngine>(ctx_.api.RecorderCookie());
                ctx_.liveEngine->UpdateUserAgent(ctx_.settings.userAgent);
            } catch (const std::exception& ex) {
                ctx_.liveUnavailableReason = ex.what();
            }

            // Create 6 child tab views
            parseTab_ = std::make_unique<ParseTab>(ctx_); parseTab_->Create(hwnd_);
            searchTab_ = std::make_unique<SearchTab>(ctx_); searchTab_->Create(hwnd_);
            uploaderTab_ = std::make_unique<UploaderTab>(ctx_); uploaderTab_->Create(hwnd_);
            favoritesTab_ = std::make_unique<FavoritesTab>(ctx_); favoritesTab_->Create(hwnd_);
            keywordTab_ = std::make_unique<KeywordTab>(ctx_); keywordTab_->Create(hwnd_);
            liveTab_ = std::make_unique<LiveTab>(ctx_); liveTab_->Create(hwnd_);
            queueWindow_ = std::make_unique<DownloadQueueWindow>(ctx_);

            ctx_.backupEngine->SetOnChanged([this] {
                PostUiTask(hwnd_, [this] { if (favoritesTab_) favoritesTab_->RefreshRules(); });
            });
            ctx_.keywordEngine->SetOnChanged([this] {
                PostUiTask(hwnd_, [this] { if (keywordTab_) keywordTab_->RefreshRules(); });
            });
            ctx_.backupEngine->StartScheduler();
            ctx_.keywordEngine->StartScheduler();

            // Bottom bar
            lblStatus_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, 0, 500, 24, hwnd_, nullptr, hi, nullptr);
            btnUpdate_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 120, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_UPDATE), hi, nullptr);
            btnAbout_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 80, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BTN_ABOUT), hi, nullptr);

            SetFontAllChildren(hwnd_, fonts_.regular);
            SendMessageW(lblAppTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.title), TRUE);
            SendMessageW(btnAccountToggle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.bold), TRUE);

            langListenerId_ = Localizer::AddListener([this] {
                PostUiTask(hwnd_, [this] { RefreshLabels(); });
            });

            RefreshLabels();
            SwitchTab(0);
            Layout();

            VerifyCurrentLogin(true);
            CheckForUpdates(false);
            SetTimer(hwnd_, kUpdateTimerId, 2 * 60 * 60 * 1000, nullptr); // 2 hours
            return 0;
        }
        case WM_SIZE:
            Layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lParam);
            mm->ptMinTrackSize.x = Scale(780, dpi_);
            mm->ptMinTrackSize.y = Scale(580, dpi_);
            return 0;
        }
        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            fonts_.CreateForDpi(dpi_);
            SetFontAllChildren(hwnd_, fonts_.regular);
            SendMessageW(lblAppTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.title), TRUE);
            SendMessageW(btnAccountToggle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.bold), TRUE);
            if (parseTab_) parseTab_->UpdateFont(fonts_);
            if (searchTab_) searchTab_->UpdateFont(fonts_);
            if (uploaderTab_) uploaderTab_->UpdateFont(fonts_);
            if (favoritesTab_) favoritesTab_->UpdateFont(fonts_);
            if (keywordTab_) keywordTab_->UpdateFont(fonts_);
            if (liveTab_) liveTab_->UpdateFont(fonts_);
            const auto* suggested = reinterpret_cast<RECT*>(lParam);
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            Layout();
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_APP_TRAY:
            tray_.HandleTrayMessage(wParam, lParam);
            return 0;
        case WM_APP_ACTIVATE_INSTANCE:
            ActivateFromAnotherInstance();
            return 0;
        case WM_TIMER:
            if (wParam == kUpdateTimerId) CheckForUpdates(false);
            return 0;
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDM_TRAY_OPEN || id == IDM_TRAY_ABOUT || id == IDM_TRAY_EXIT) {
                tray_.HandleCommand(static_cast<UINT>(id));
                return 0;
            }
            if (id == IDM_ADD_ACCOUNT_QR) {
                ShowQrLoginWindow(ctx_, hwnd_, [this](const std::string& cookie, std::optional<int64_t> exp) {
                    AddAccountWithCookie(cookie, exp);
                });
                return 0;
            }
            if (id == IDM_ADD_ACCOUNT_COOKIE) {
                auto cookie = ShowCookieLoginDialog(ctx_, hwnd_);
                if (cookie) AddAccountWithCookie(*cookie, std::nullopt);
                return 0;
            }
            if (code == BN_CLICKED) {
                switch (id) {
                    case IDC_BTN_QUEUE:
                        if (queueWindow_) queueWindow_->ShowOrActivate(hwnd_);
                        break;
                    case IDC_BTN_SETTINGS:
                        ShowSettingsWindow(ctx_, hwnd_);
                        break;
                    case IDC_BTN_ACC_TOGGLE: {
                        accountExpanded_ = !accountExpanded_;
                        int cmd = accountExpanded_ ? SW_SHOW : SW_HIDE;
                        for (HWND h : {btnAddAccount_, btnVerifyLogin_, btnLogout_, lblSavedAccounts_, cbSavedAccounts_, btnSwitchAccount_, btnRemoveAccount_, lblAccountNotice_}) {
                            ShowWindow(h, cmd);
                        }
                        RefreshLabels();
                        Layout();
                        InvalidateRect(hwnd_, nullptr, TRUE);
                        break;
                    }
                    case IDC_BTN_ADD_ACC:
                        ShowAddAccountMenu();
                        break;
                    case IDC_BTN_VERIFY:
                        VerifyCurrentLogin(false);
                        break;
                    case IDC_BTN_LOGOUT:
                        LogoutCurrentAccount();
                        break;
                    case IDC_BTN_SWITCH_ACC:
                        SwitchSelectedAccount();
                        break;
                    case IDC_BTN_REMOVE_ACC:
                        RemoveSelectedAccount();
                        break;
                    case IDC_BTN_UPDATE:
                        if (availableRelease_) ShowUpdateWindow(ctx_, hwnd_, *availableRelease_);
                        else if (updateCheckFailed_) CheckForUpdates(true);
                        break;
                    case IDC_BTN_ABOUT:
                        ShowAboutWindow(ctx_, hwnd_);
                        break;
                }
            }
            return 0;
        }
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lParam);
            if (nm->idFrom == IDC_TAB_CTRL && nm->code == TCN_SELCHANGE) {
                int sel = TabCtrl_GetCurSel(tabControl_);
                SwitchTab(sel);
            } else if (nm->idFrom == IDC_BTN_ADD_ACC && nm->code == BCN_DROPDOWN) {
                ShowAddAccountMenu();
            }
            return 0;
        }
        case WM_CLOSE: {
            if (!forceExit_ && ctx_.settings.allowBackground) {
                try {
                    EnterBackgroundTray();
                    return 0;
                } catch (const std::exception& ex) {
                    SetTextUtf8(lblStatus_, Localizer::Dynamic(std::string("后台运行不可用：") + ex.what()));
                }
            }
            RequestExitApplication();
            return 0;
        }
        case WM_DESTROY:
            KillTimer(hwnd_, kUpdateTimerId);
            tray_.RemoveIcon();
            if (ctx_.backupEngine) ctx_.backupEngine->StopScheduler();
            if (ctx_.keywordEngine) ctx_.keywordEngine->StopScheduler();
            if (ctx_.liveEngine) ctx_.liveEngine->StopAll();
            ctx_.queue.CancelAllAndWait();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void MainWindow::ActivateFromAnotherInstance() {
    if (tray_.IsActive()) tray_.Restore();
    else {
        ShowWindow(hwnd_, SW_SHOW);
        if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
    }
    if (exclusiveHwnd_ && IsWindow(exclusiveHwnd_)) {
        ShowWindow(exclusiveHwnd_, SW_SHOW);
        SetForegroundWindow(exclusiveHwnd_);
    }
}

void MainWindow::EnterBackgroundTray() {
    std::vector<HWND> others;
    if (queueWindow_ && queueWindow_->Hwnd()) others.push_back(queueWindow_->Hwnd());
    tray_.Enter(hwnd_, others,
        [this] { tray_.Restore(); },
        [this] { ShowAboutWindow(ctx_, hwnd_); },
        [this] { RequestExitApplication(); });
}

void MainWindow::RequestExitApplication() {
    if (ctx_.queue.HasActive()) {
        bool ok = ShowConfirmDialog(hwnd_, "BiliDesktop",
            Localizer::Translate("仍有下载任务正在进行，确定退出并中断下载？"));
        if (!ok) return;
    }
    forceExit_ = true;
    tray_.RemoveIcon();
    DestroyWindow(hwnd_);
}

void MainWindow::BeginExclusive(HWND exclusiveHwnd) {
    exclusiveHwnd_ = exclusiveHwnd;
    EnableWindow(hwnd_, FALSE);
    if (queueWindow_ && queueWindow_->Hwnd()) EnableWindow(queueWindow_->Hwnd(), FALSE);
}

void MainWindow::EndExclusive(HWND exclusiveHwnd) {
    if (exclusiveHwnd_ == exclusiveHwnd) exclusiveHwnd_ = nullptr;
    EnableWindow(hwnd_, TRUE);
    if (queueWindow_ && queueWindow_->Hwnd()) EnableWindow(queueWindow_->Hwnd(), TRUE);
    if (IsWindowVisible(hwnd_)) SetForegroundWindow(hwnd_);
}

void MainWindow::ShowAddAccountMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, IDM_ADD_ACCOUNT_QR, Localizer::TranslateW("扫码登录").c_str());
    AppendMenuW(menu, MF_STRING, IDM_ADD_ACCOUNT_COOKIE, Localizer::TranslateW("手动输入 Cookie 登录").c_str());
    RECT rc{};
    GetWindowRect(btnAddAccount_, &rc);
    TrackPopupMenuEx(menu, TPM_LEFTALIGN | TPM_TOPALIGN, rc.left, rc.bottom, hwnd_, nullptr);
    DestroyMenu(menu);
}

void MainWindow::SwitchTab(int index) {
    activeTab_ = std::clamp(index, 0, 5);
    TabCtrl_SetCurSel(tabControl_, activeTab_);
    HWND pages[6] = {
        parseTab_ ? parseTab_->Hwnd() : nullptr,
        searchTab_ ? searchTab_->Hwnd() : nullptr,
        uploaderTab_ ? uploaderTab_->Hwnd() : nullptr,
        favoritesTab_ ? favoritesTab_->Hwnd() : nullptr,
        keywordTab_ ? keywordTab_->Hwnd() : nullptr,
        liveTab_ ? liveTab_->Hwnd() : nullptr,
    };
    for (int i = 0; i < 6; ++i) {
        if (pages[i]) ShowWindow(pages[i], i == activeTab_ ? SW_SHOW : SW_HIDE);
    }
    if (activeTab_ == 3 && favoritesTab_) favoritesTab_->RefreshRules();
    if (activeTab_ == 4 && keywordTab_) keywordTab_->RefreshRules();
    if (activeTab_ == 5 && liveTab_) liveTab_->RefreshRooms();
    Layout();
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void MainWindow::RefreshLabels() {
    SetTextUtf8(btnQueue_, Localizer::Translate("下载任务"));
    SetTextUtf8(btnSettings_, Localizer::Translate("设置"));
    SetTextUtf8(btnAccountToggle_, std::string(accountExpanded_ ? "▾ " : "▸ ") + Localizer::Translate("账号"));
    SetTextUtf8(btnAddAccount_, Localizer::Translate("添加账号"));
    SetTextUtf8(btnVerifyLogin_, Localizer::Translate("验证登录"));
    SetTextUtf8(btnLogout_, Localizer::Translate("退出登录"));
    SetTextUtf8(lblSavedAccounts_, Localizer::Translate("本机账户"));
    SetTextUtf8(btnSwitchAccount_, Localizer::Translate("使用此账户"));
    SetTextUtf8(btnRemoveAccount_, Localizer::Translate("移除账户"));
    SetTextUtf8(btnAbout_, Localizer::Translate("关于"));
    if (availableRelease_) {
        SetTextUtf8(btnUpdate_, Localizer::Translate("更新可用") + " " + availableRelease_->version);
    } else if (updateCheckFailed_) {
        SetTextUtf8(btnUpdate_, Localizer::Translate("重试更新检查"));
    }

    static const char* tabTitles[6] = {"视频解析", "搜索视频", "搜索 UP 主", "收藏夹", "关键词查找", "直播录制"};
    for (int i = 0; i < 6; ++i) {
        auto w = Localizer::TranslateW(tabTitles[i]);
        TCITEMW ti{};
        ti.mask = TCIF_TEXT;
        ti.pszText = w.data();
        TabCtrl_SetItem(tabControl_, i, &ti);
    }

    UpdateAccountUi();
    if (parseTab_) parseTab_->RefreshLabels();
    if (searchTab_) searchTab_->RefreshLabels();
    if (uploaderTab_) uploaderTab_->RefreshLabels();
    if (favoritesTab_) favoritesTab_->RefreshLabels();
    if (keywordTab_) keywordTab_->RefreshLabels();
    if (liveTab_) liveTab_->RefreshLabels();
    if (queueWindow_) queueWindow_->RefreshLabels();
    Layout();
}

void MainWindow::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int pad = Scale(16, dpi_);
    int gap = Scale(8, dpi_);
    int innerW = std::max(200, w - pad * 2);
    int y = pad;

    // Header row
    int btnH = Scale(28, dpi_);
    int setW = MeasureButtonWidth(btnSettings_, dpi_, 80);
    int qW = MeasureButtonWidth(btnQueue_, dpi_, 90);
    MoveWindow(lblAppTitle_, pad, y, std::max(120, innerW - setW - qW - gap * 2), Scale(30, dpi_), TRUE);
    MoveWindow(btnQueue_, pad + innerW - setW - qW - gap, y, qW, btnH, TRUE);
    MoveWindow(btnSettings_, pad + innerW - setW, y, setW, btnH, TRUE);
    y += Scale(36, dpi_);

    // Account bar
    int togW = MeasureButtonWidth(btnAccountToggle_, dpi_, 90);
    MoveWindow(btnAccountToggle_, pad, y, togW, Scale(24, dpi_), TRUE);
    MoveWindow(lblLoginStatus_, pad + togW + Scale(10, dpi_), y, std::max(100, innerW - togW - Scale(10, dpi_)), Scale(24, dpi_), TRUE);
    y += Scale(28, dpi_);

    if (accountExpanded_) {
        int ax = pad + Scale(12, dpi_);
        int rowH = Scale(26, dpi_);
        int addW = MeasureButtonWidth(btnAddAccount_, dpi_, 110, 38);
        int verW = MeasureButtonWidth(btnVerifyLogin_, dpi_, 88);
        int logW = MeasureButtonWidth(btnLogout_, dpi_, 88);
        MoveWindow(btnAddAccount_, ax, y, addW, rowH, TRUE); ax += addW + gap;
        MoveWindow(btnVerifyLogin_, ax, y, verW, rowH, TRUE); ax += verW + gap;
        MoveWindow(btnLogout_, ax, y, logW, rowH, TRUE);
        y += rowH + Scale(6, dpi_);

        ax = pad + Scale(12, dpi_);
        int savedLblW = std::max(Scale(72, dpi_), MeasureTextWidth(lblSavedAccounts_, dpi_) + Scale(8, dpi_));
        int swW = MeasureButtonWidth(btnSwitchAccount_, dpi_, 92);
        int rmW = MeasureButtonWidth(btnRemoveAccount_, dpi_, 92);
        MoveWindow(lblSavedAccounts_, ax, y, savedLblW, rowH, TRUE); ax += savedLblW + Scale(4, dpi_);
        MoveWindow(cbSavedAccounts_, ax, y, Scale(240, dpi_), rowH, TRUE); ax += Scale(248, dpi_);
        MoveWindow(btnSwitchAccount_, ax, y, swW, rowH, TRUE); ax += swW + gap;
        MoveWindow(btnRemoveAccount_, ax, y, rmW, rowH, TRUE);
        y += rowH + Scale(4, dpi_);

        MoveWindow(lblAccountNotice_, pad + Scale(12, dpi_), y, std::max(100, innerW - Scale(12, dpi_)), Scale(20, dpi_), TRUE);
        y += Scale(24, dpi_);
    }

    y += Scale(4, dpi_);
    int bottomH = Scale(28, dpi_);
    int tabH = std::max(Scale(200, dpi_), h - y - bottomH - pad - Scale(10, dpi_));
    MoveWindow(tabControl_, pad, y, innerW, tabH, TRUE);

    RECT tabRc{pad, y, pad + innerW, y + tabH};
    TabCtrl_AdjustRect(tabControl_, FALSE, &tabRc);
    int innerPad = Scale(10, dpi_);
    int cx = tabRc.left + innerPad;
    int cy = tabRc.top + innerPad;
    int cw = std::max<int>(100, static_cast<int>(tabRc.right - tabRc.left) - innerPad * 2);
    int ch = std::max<int>(100, static_cast<int>(tabRc.bottom - tabRc.top) - innerPad * 2);

    HWND pages[6] = {
        parseTab_ ? parseTab_->Hwnd() : nullptr,
        searchTab_ ? searchTab_->Hwnd() : nullptr,
        uploaderTab_ ? uploaderTab_->Hwnd() : nullptr,
        favoritesTab_ ? favoritesTab_->Hwnd() : nullptr,
        keywordTab_ ? keywordTab_->Hwnd() : nullptr,
        liveTab_ ? liveTab_->Hwnd() : nullptr,
    };
    for (HWND p : pages) {
        if (p) SetWindowPos(p, HWND_TOP, cx, cy, cw, ch, SWP_NOACTIVATE);
    }

    int by = y + tabH + Scale(10, dpi_);
    int aboutW = Scale(78, dpi_);
    int updW = (availableRelease_ || updateCheckFailed_) ? Scale(132, dpi_) : 0;
    MoveWindow(btnAbout_, pad + innerW - aboutW, by, aboutW, bottomH, TRUE);
    if (updW > 0) {
        MoveWindow(btnUpdate_, pad + innerW - aboutW - updW - gap, by, updW, bottomH, TRUE);
        ShowWindow(btnUpdate_, SW_SHOW);
    } else {
        ShowWindow(btnUpdate_, SW_HIDE);
    }
    int statusW = std::max(80, innerW - aboutW - (updW > 0 ? updW + gap : 0) - gap);
    MoveWindow(lblStatus_, pad, by, statusW, bottomH, TRUE);
}

void MainWindow::LoadSavedAccountsOnStartup() {
    try {
        auto [saved, legacy] = CredentialStore::LoadAccounts();
        savedAccounts_ = std::move(saved);
        if (savedAccounts_.activeMid) {
            for (const auto& a : savedAccounts_.accounts) {
                if (a.mid == *savedAccounts_.activeMid) {
                    ctx_.api.SetCookie(a.credential.cookie);
                    activeExpiresUnix_ = a.credential.expiresUnix;
                    break;
                }
            }
        } else if (legacy) {
            ctx_.api.SetCookie(legacy->cookie);
            activeExpiresUnix_ = legacy->expiresUnix;
        }
    } catch (...) {}
}

void MainWindow::UpdateAccountUi() {
    SendMessageW(cbSavedAccounts_, CB_RESETCONTENT, 0, 0);
    int selIdx = -1;
    std::string activeName;
    for (size_t i = 0; i < savedAccounts_.accounts.size(); ++i) {
        auto w = ToWide(savedAccounts_.accounts[i].Label());
        SendMessageW(cbSavedAccounts_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
        if (savedAccounts_.activeMid && savedAccounts_.accounts[i].mid == *savedAccounts_.activeMid) {
            selIdx = static_cast<int>(i);
            activeName = savedAccounts_.accounts[i].name;
        }
    }
    if (selIdx >= 0) SendMessageW(cbSavedAccounts_, CB_SETCURSEL, selIdx, 0);
    else if (!savedAccounts_.accounts.empty()) SendMessageW(cbSavedAccounts_, CB_SETCURSEL, 0, 0);

    if (!activeName.empty()) {
        std::string status = activeExpiresUnix_
            ? (activeName + " · 已登录 · Cookie 到期时间 " + FormatLocalTime(*activeExpiresUnix_))
            : (activeName + " · 已登录 · 有效期未知");
        SetTextUtf8(lblLoginStatus_, Localizer::Dynamic(status));
    } else {
        SetTextUtf8(lblLoginStatus_, Localizer::Translate("未登录"));
    }
}

void MainWindow::VerifyCurrentLogin(bool silentIfEmpty) {
    if (silentIfEmpty && !savedAccounts_.activeMid && ctx_.api.RecorderCookie().empty()) {
        UpdateAccountUi();
        return;
    }
    SetTextUtf8(lblAccountNotice_, Localizer::Translate("正在验证登录状态…"));
    std::thread([this] {
        try {
            auto info = ctx_.api.GetAccountInfo();
            PostUiTask(hwnd_, [this, info] {
                bool found = false;
                for (auto& a : savedAccounts_.accounts) {
                    if (a.mid == info.mid) { a.name = info.name; found = true; break; }
                }
                savedAccounts_.activeMid = info.mid;
                if (ctx_.liveEngine) ctx_.liveEngine->UpdateCookie(ctx_.api.RecorderCookie());
                if (found) {
                    try { CredentialStore::SaveAccounts(savedAccounts_); } catch (...) {}
                }
                UpdateAccountUi();
                SetTextUtf8(lblAccountNotice_, Localizer::Translate("登录状态有效"));
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err] {
                SetTextUtf8(lblAccountNotice_, Localizer::Dynamic("验证失败：" + err));
            });
        }
    }).detach();
}

void MainWindow::AddAccountWithCookie(const std::string& cookie, std::optional<int64_t> expiresUnix) {
    SetTextUtf8(lblAccountNotice_, Localizer::Translate("正在验证登录状态…"));
    std::thread([this, cookie, expiresUnix] {
        try {
            auto info = ctx_.api.GetAccountInfo(cookie);
            PostUiTask(hwnd_, [this, info, cookie, expiresUnix] {
                SavedBiliAccount entry{info.mid, info.name, StoredCredential{cookie, expiresUnix}};
                bool replaced = false;
                for (auto& a : savedAccounts_.accounts) {
                    if (a.mid == info.mid) { a = entry; replaced = true; break; }
                }
                if (!replaced) savedAccounts_.accounts.push_back(entry);
                savedAccounts_.activeMid = info.mid;
                activeExpiresUnix_ = expiresUnix;
                ctx_.api.SetCookie(cookie);
                if (ctx_.liveEngine) ctx_.liveEngine->UpdateCookie(ctx_.api.RecorderCookie());
                try { CredentialStore::SaveAccounts(savedAccounts_); } catch (...) {}
                UpdateAccountUi();
                SetTextUtf8(lblAccountNotice_, Localizer::Translate("账号已保存并切换"));
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err] {
                SetTextUtf8(lblAccountNotice_, Localizer::Dynamic("登录失败：" + err));
            });
        }
    }).detach();
}

void MainWindow::SwitchSelectedAccount() {
    int sel = static_cast<int>(SendMessageW(cbSavedAccounts_, CB_GETCURSEL, 0, 0));
    if (sel < 0 || sel >= static_cast<int>(savedAccounts_.accounts.size())) return;
    const auto& acc = savedAccounts_.accounts[sel];
    savedAccounts_.activeMid = acc.mid;
    activeExpiresUnix_ = acc.credential.expiresUnix;
    ctx_.api.SetCookie(acc.credential.cookie);
    if (ctx_.liveEngine) ctx_.liveEngine->UpdateCookie(ctx_.api.RecorderCookie());
    try { CredentialStore::SaveAccounts(savedAccounts_); } catch (...) {}
    UpdateAccountUi();
    SetTextUtf8(lblAccountNotice_, Localizer::Translate("已切换账户"));
}

void MainWindow::RemoveSelectedAccount() {
    int sel = static_cast<int>(SendMessageW(cbSavedAccounts_, CB_GETCURSEL, 0, 0));
    if (sel < 0 || sel >= static_cast<int>(savedAccounts_.accounts.size())) return;
    int64_t mid = savedAccounts_.accounts[sel].mid;
    savedAccounts_.accounts.erase(savedAccounts_.accounts.begin() + sel);
    if (savedAccounts_.activeMid && *savedAccounts_.activeMid == mid) {
        savedAccounts_.activeMid.reset();
        activeExpiresUnix_.reset();
        ctx_.api.SetCookie("");
        if (ctx_.liveEngine) ctx_.liveEngine->UpdateCookie("");
    }
    try {
        if (savedAccounts_.accounts.empty()) CredentialStore::Delete();
        else CredentialStore::SaveAccounts(savedAccounts_);
    } catch (...) {}
    UpdateAccountUi();
    SetTextUtf8(lblAccountNotice_, Localizer::Translate("账户已移除"));
}

void MainWindow::LogoutCurrentAccount() {
    savedAccounts_.activeMid.reset();
    activeExpiresUnix_.reset();
    ctx_.api.SetCookie("");
    if (ctx_.liveEngine) ctx_.liveEngine->UpdateCookie("");
    try {
        if (!savedAccounts_.accounts.empty()) CredentialStore::SaveAccounts(savedAccounts_);
    } catch (...) {}
    UpdateAccountUi();
    SetTextUtf8(lblAccountNotice_, Localizer::Translate("已退出当前账号"));
}

void MainWindow::CheckForUpdates(bool userInitiated) {
    std::string zone = UpdateChecker::CurrentTimeZoneId();
    std::thread([this, zone, userInitiated] {
        try {
            auto rel = UpdateChecker::Check(zone, &stopping_);
            if (stopping_.load()) return;
            PostUiTask(hwnd_, [this, rel, userInitiated] {
                updateCheckFailed_ = false;
                availableRelease_ = rel;
                RefreshLabels();
                Layout();
                if (rel && (userInitiated || promptedReleaseVersion_ != rel->version)) {
                    promptedReleaseVersion_ = rel->version;
                    ShowUpdateWindow(ctx_, hwnd_, *rel);
                }
            });
        } catch (...) {
            if (stopping_.load()) return;
            PostUiTask(hwnd_, [this, userInitiated] {
                updateCheckFailed_ = true;
                RefreshLabels();
                Layout();
                if (userInitiated) SetTextUtf8(lblStatus_, Localizer::Translate("更新检查失败，请检查网络连接后重试。"));
            });
        }
    }).detach();
}

} // namespace bili::ui
