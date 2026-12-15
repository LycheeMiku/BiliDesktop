#include "ui/settings_window.hpp"
#include "core/app_settings.hpp"
#include "core/localizer.hpp"
#include "core/media_download.hpp"
#include "core/startup_registration.hpp"
#include "core/utf8.hpp"
#include "ui/dpi_theme.hpp"

namespace bili::ui {

namespace {

constexpr const wchar_t* kSettingsClass = L"BiliDesktopSettingsWindow";
enum {
    IDC_LANG = 3501,
    IDC_STARTUP,
    IDC_BG,
    IDC_USE_DEF_DIR,
    IDC_BROWSE_DIR,
    IDC_CONNS,
    IDC_CACHE,
    IDC_MAX_TASKS,
    IDC_UNLIMITED,
    IDC_UA_PRESET,
    IDC_UA_BOX,
    IDC_OK,
    IDC_APPLY,
    IDC_CANCEL,
};

struct SettingsState {
    AppContext* ctx = nullptr;
    HWND hwnd = nullptr;
    UiFonts fonts;
    UINT dpi = 96;

    HWND grpGeneral = nullptr;
    HWND lblLang = nullptr, cbLang = nullptr;
    HWND cbStartup = nullptr, cbBg = nullptr;

    HWND grpDownload = nullptr;
    HWND cbUseDefaultDir = nullptr;
    HWND editDir = nullptr, btnBrowseDir = nullptr;
    HWND lblConns = nullptr, cbConns = nullptr;
    HWND lblCache = nullptr, cbCache = nullptr;
    HWND lblMaxTasks = nullptr, editMaxTasks = nullptr, cbUnlimited = nullptr;

    HWND grpUa = nullptr;
    HWND lblUaPreset = nullptr, cbUaPreset = nullptr, editUa = nullptr;

    HWND lblStatus = nullptr;
    HWND btnOk = nullptr, btnApply = nullptr, btnCancel = nullptr;
    bool updatingUa = false;
};

void RefreshSettingsLabels(SettingsState* st) {
    SetTextUtf8(st->hwnd, Localizer::Translate("设置"));
    SetTextUtf8(st->grpGeneral, Localizer::Translate("常规"));
    SetTextUtf8(st->lblLang, Localizer::Translate("语言"));
    SetTextUtf8(st->cbStartup, Localizer::Translate("登录时启动（后台运行）"));
    SetTextUtf8(st->cbBg, Localizer::Translate("允许后台运行"));
    SetTextUtf8(st->grpDownload, Localizer::Translate("下载设置"));
    SetTextUtf8(st->cbUseDefaultDir, Localizer::Translate("使用默认视频下载目录（关闭后每次询问）"));
    SetTextUtf8(st->btnBrowseDir, Localizer::Translate("选择目录"));
    SetTextUtf8(st->lblConns, Localizer::Translate("每任务连接数"));
    SetTextUtf8(st->lblCache, Localizer::Translate("内存缓存（MiB）"));
    SetTextUtf8(st->lblMaxTasks, Localizer::Translate("最大并发任务数"));
    SetTextUtf8(st->cbUnlimited, Localizer::Translate("不限"));
    SetTextUtf8(st->lblUaPreset, Localizer::Translate("预设"));
    SetTextUtf8(st->btnOk, Localizer::Translate("确定"));
    SetTextUtf8(st->btnApply, Localizer::Translate("应用"));
    SetTextUtf8(st->btnCancel, Localizer::Translate("取消"));

    int uaSel = static_cast<int>(SendMessageW(st->cbUaPreset, CB_GETCURSEL, 0, 0));
    SendMessageW(st->cbUaPreset, CB_RESETCONTENT, 0, 0);
    for (const auto& p : GetUserAgentPresets()) {
        auto w = ToWide(p.DisplayName());
        SendMessageW(st->cbUaPreset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    if (uaSel >= 0) SendMessageW(st->cbUaPreset, CB_SETCURSEL, uaSel, 0);
}

void SyncUaPresetSelection(SettingsState* st) {
    std::string cur = Trim(GetTextUtf8(st->editUa));
    const auto& presets = GetUserAgentPresets();
    int matchIdx = static_cast<int>(presets.size()) - 1;
    for (size_t i = 0; i < presets.size(); ++i) {
        if (presets[i].value && *presets[i].value == cur) { matchIdx = static_cast<int>(i); break; }
    }
    st->updatingUa = true;
    SendMessageW(st->cbUaPreset, CB_SETCURSEL, matchIdx, 0);
    st->updatingUa = false;
}

bool ApplySettings(SettingsState* st) {
    try {
        AppSettingsData next = st->ctx->settings;
        int langIdx = static_cast<int>(SendMessageW(st->cbLang, CB_GETCURSEL, 0, 0));
        next.language = (langIdx == 1) ? "zh-TW" : (langIdx == 2 ? "en" : "zh-CN");
        next.allowBackground = SendMessageW(st->cbBg, BM_GETCHECK, 0, 0) == BST_CHECKED;
        next.useDefaultVideoDirectory = SendMessageW(st->cbUseDefaultDir, BM_GETCHECK, 0, 0) == BST_CHECKED;
        next.downloadDirectory = Trim(GetTextUtf8(st->editDir));
        if (next.downloadDirectory.empty() || !std::filesystem::exists(PathFromUtf8(next.downloadDirectory))) {
            throw std::runtime_error("下载目录不存在。");
        }

        int conns = std::stoi(Trim(GetTextUtf8(st->cbConns)));
        int cache = std::stoi(Trim(GetTextUtf8(st->cbCache)));
        bool unlim = SendMessageW(st->cbUnlimited, BM_GETCHECK, 0, 0) == BST_CHECKED;
        int maxTasks = unlim ? 0 : std::stoi(Trim(GetTextUtf8(st->editMaxTasks)));
        if (!unlim && maxTasks < 1) throw std::invalid_argument("最大并发任务数必须为正整数。");
        TransferOptions opts{conns, cache, maxTasks};
        MediaDownload::Configure(opts);
        next.transfer = opts;

        std::string ua = Trim(GetTextUtf8(st->editUa));
        st->ctx->api.SetUserAgent(ua);
        next.userAgent = ua;

        bool wantStartup = SendMessageW(st->cbStartup, BM_GETCHECK, 0, 0) == BST_CHECKED;
        WindowsStartupStore startupStore;
        auto curStartup = StartupRegistration::GetState(startupStore, ExecutablePath());
        if (wantStartup != (curStartup == StartupState::Enabled)) {
            StartupRegistration::SetEnabled(startupStore, ExecutablePath(), wantStartup);
        }

        AppSettings::SaveAll(next);
        st->ctx->settings = next;
        Localizer::Apply(next.language);
        RefreshSettingsLabels(st);
        if (st->ctx->refreshAfterSettingsChange) st->ctx->refreshAfterSettingsChange();
        SetTextUtf8(st->lblStatus, Localizer::Translate("设置已应用。"));
        return true;
    } catch (const std::exception& ex) {
        SetTextUtf8(st->lblStatus, Localizer::Dynamic(std::string("设置失败：") + ex.what()));
        return false;
    }
}

LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<SettingsState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        st->hwnd = hwnd;
    }
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_CREATE: {
            st->dpi = GetWindowDpiSafe(hwnd);
            st->fonts.CreateForDpi(st->dpi);
            HINSTANCE hi = st->ctx->hInstance;
            UINT d = st->dpi;
            int pad = Scale(18, d);
            int gw = Scale(660, d);
            int rowH = Scale(26, d);
            int y = pad;

            // General Group
            int gh1 = Scale(104, d);
            st->grpGeneral = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, pad, y, gw, gh1, hwnd, nullptr, hi, nullptr);
            int iy = y + Scale(24, d);
            st->lblLang = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, pad + Scale(14, d), iy, Scale(115, d), rowH, hwnd, nullptr, hi, nullptr);
            st->cbLang = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, pad + Scale(132, d), iy, Scale(160, d), rowH, hwnd, reinterpret_cast<HMENU>(IDC_LANG), hi, nullptr);
            SendMessageW(st->cbLang, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"简体中文"));
            SendMessageW(st->cbLang, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"繁體中文"));
            SendMessageW(st->cbLang, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"English"));
            iy += rowH + Scale(12, d);
            st->cbStartup = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, pad + Scale(14, d), iy, Scale(260, d), Scale(24, d), hwnd, reinterpret_cast<HMENU>(IDC_STARTUP), hi, nullptr);
            st->cbBg = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, pad + Scale(290, d), iy, Scale(240, d), Scale(24, d), hwnd, reinterpret_cast<HMENU>(IDC_BG), hi, nullptr);
            y += gh1 + Scale(12, d);

            // Download Group
            int gh2 = Scale(176, d);
            st->grpDownload = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, pad, y, gw, gh2, hwnd, nullptr, hi, nullptr);
            iy = y + Scale(22, d);
            st->cbUseDefaultDir = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, pad + Scale(14, d), iy, gw - Scale(28, d), Scale(24, d), hwnd, reinterpret_cast<HMENU>(IDC_USE_DEF_DIR), hi, nullptr);
            iy += Scale(30, d);
            int brW = Scale(96, d);
            st->editDir = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_READONLY, pad + Scale(14, d), iy, gw - Scale(36, d) - brW, rowH, hwnd, nullptr, hi, nullptr);
            st->btnBrowseDir = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, pad + gw - Scale(14, d) - brW, iy, brW, rowH, hwnd, reinterpret_cast<HMENU>(IDC_BROWSE_DIR), hi, nullptr);
            iy += rowH + Scale(12, d);

            st->lblConns = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, pad + Scale(14, d), iy, Scale(138, d), rowH, hwnd, nullptr, hi, nullptr);
            st->cbConns = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWN, pad + Scale(156, d), iy, Scale(78, d), rowH, hwnd, reinterpret_cast<HMENU>(IDC_CONNS), hi, nullptr);
            for (const wchar_t* v : {L"1", L"4", L"8", L"16", L"32", L"64"}) SendMessageW(st->cbConns, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(v));
            st->lblCache = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, pad + Scale(256, d), iy, Scale(140, d), rowH, hwnd, nullptr, hi, nullptr);
            st->cbCache = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWN, pad + Scale(400, d), iy, Scale(78, d), rowH, hwnd, reinterpret_cast<HMENU>(IDC_CACHE), hi, nullptr);
            for (const wchar_t* v : {L"0", L"16", L"64", L"128", L"256", L"512"}) SendMessageW(st->cbCache, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(v));
            iy += rowH + Scale(12, d);

            st->lblMaxTasks = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, pad + Scale(14, d), iy, Scale(138, d), rowH, hwnd, nullptr, hi, nullptr);
            st->editMaxTasks = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER, pad + Scale(156, d), iy, Scale(78, d), rowH, hwnd, reinterpret_cast<HMENU>(IDC_MAX_TASKS), hi, nullptr);
            st->cbUnlimited = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, pad + Scale(256, d), iy, Scale(130, d), Scale(24, d), hwnd, reinterpret_cast<HMENU>(IDC_UNLIMITED), hi, nullptr);
            y += gh2 + Scale(12, d);

            // User-Agent Group
            int gh3 = Scale(108, d);
            st->grpUa = CreateWindowExW(0, L"BUTTON", L"User-Agent", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, pad, y, gw, gh3, hwnd, nullptr, hi, nullptr);
            iy = y + Scale(24, d);
            st->lblUaPreset = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, pad + Scale(14, d), iy, Scale(115, d), rowH, hwnd, nullptr, hi, nullptr);
            st->cbUaPreset = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, pad + Scale(132, d), iy, Scale(260, d), rowH, hwnd, reinterpret_cast<HMENU>(IDC_UA_PRESET), hi, nullptr);
            iy += rowH + Scale(10, d);
            st->editUa = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, pad + Scale(14, d), iy, gw - Scale(28, d), rowH, hwnd, reinterpret_cast<HMENU>(IDC_UA_BOX), hi, nullptr);
            y += gh3 + Scale(12, d);

            st->lblStatus = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, pad, y, gw, Scale(22, d), hwnd, nullptr, hi, nullptr);
            y += Scale(28, d);

            int bw = Scale(90, d);
            int bh = Scale(28, d);
            st->btnOk = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, pad + gw - bw * 3 - Scale(16, d), y, bw, bh, hwnd, reinterpret_cast<HMENU>(IDC_OK), hi, nullptr);
            st->btnApply = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, pad + gw - bw * 2 - Scale(8, d), y, bw, bh, hwnd, reinterpret_cast<HMENU>(IDC_APPLY), hi, nullptr);
            st->btnCancel = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, pad + gw - bw, y, bw, bh, hwnd, reinterpret_cast<HMENU>(IDC_CANCEL), hi, nullptr);

            SetFontAllChildren(hwnd, st->fonts.regular);
            for (HWND cb : {st->cbLang, st->cbConns, st->cbCache, st->cbUaPreset}) SetupComboDropHeight(cb);
            EnsureChildrenClipSiblings(hwnd);
            for (HWND grp : {st->grpGeneral, st->grpDownload, st->grpUa}) SetupGroupBox(grp, false);
            RefreshSettingsLabels(st);

            // Populate initial state
            const auto& cur = st->ctx->settings;
            SendMessageW(st->cbLang, CB_SETCURSEL, cur.language == "zh-TW" ? 1 : (cur.language == "en" ? 2 : 0), 0);
            SendMessageW(st->cbBg, BM_SETCHECK, cur.allowBackground ? BST_CHECKED : BST_UNCHECKED, 0);
            SendMessageW(st->cbUseDefaultDir, BM_SETCHECK, cur.useDefaultVideoDirectory ? BST_CHECKED : BST_UNCHECKED, 0);
            SetTextUtf8(st->editDir, cur.downloadDirectory);
            SetTextUtf8(st->cbConns, std::to_string(cur.transfer.connections));
            SetTextUtf8(st->cbCache, std::to_string(cur.transfer.cacheMiB));
            bool unlim = cur.transfer.maxConcurrentTasks == 0;
            SendMessageW(st->cbUnlimited, BM_SETCHECK, unlim ? BST_CHECKED : BST_UNCHECKED, 0);
            SetTextUtf8(st->editMaxTasks, std::to_string(unlim ? 4 : cur.transfer.maxConcurrentTasks));
            EnableWindow(st->editMaxTasks, unlim ? FALSE : TRUE);

            st->updatingUa = true;
            SetTextUtf8(st->editUa, cur.userAgent);
            st->updatingUa = false;
            SyncUaPresetSelection(st);

            try {
                WindowsStartupStore sstore;
                auto sstate = StartupRegistration::GetState(sstore, ExecutablePath());
                SendMessageW(st->cbStartup, BM_SETCHECK, sstate == StartupState::Enabled ? BST_CHECKED : BST_UNCHECKED, 0);
                if (sstate == StartupState::OtherVersion) {
                    SetTextUtf8(st->lblStatus, Localizer::Translate("启动项指向旧版；勾选后切换到当前版本。"));
                } else if (sstate == StartupState::Other) {
                    EnableWindow(st->cbStartup, FALSE);
                }
            } catch (...) {
                EnableWindow(st->cbStartup, FALSE);
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_BROWSE_DIR && code == BN_CLICKED) {
                auto p = PickFolderDialog(hwnd, Localizer::Translate("选择目录"), GetTextUtf8(st->editDir));
                if (p) SetTextUtf8(st->editDir, *p);
            } else if (id == IDC_UNLIMITED && code == BN_CLICKED) {
                bool u = SendMessageW(st->cbUnlimited, BM_GETCHECK, 0, 0) == BST_CHECKED;
                EnableWindow(st->editMaxTasks, u ? FALSE : TRUE);
            } else if (id == IDC_UA_PRESET && code == CBN_SELCHANGE && !st->updatingUa) {
                int sel = static_cast<int>(SendMessageW(st->cbUaPreset, CB_GETCURSEL, 0, 0));
                const auto& presets = GetUserAgentPresets();
                if (sel >= 0 && sel < static_cast<int>(presets.size()) && presets[sel].value) {
                    st->updatingUa = true;
                    SetTextUtf8(st->editUa, *presets[sel].value);
                    st->updatingUa = false;
                }
            } else if (id == IDC_UA_BOX && code == EN_CHANGE && !st->updatingUa) {
                SyncUaPresetSelection(st);
            } else if (id == IDC_APPLY && code == BN_CLICKED) {
                ApplySettings(st);
            } else if (id == IDC_OK && code == BN_CLICKED) {
                if (ApplySettings(st)) DestroyWindow(hwnd);
            } else if (id == IDC_CANCEL && code == BN_CLICKED) {
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
            break;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st->ctx->endExclusive) st->ctx->endExclusive(hwnd);
            delete st;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void ShowSettingsWindow(AppContext& ctx, HWND owner) {
    RegisterClassOnce(ctx.hInstance, kSettingsClass, SettingsWndProc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
    UINT dpi = GetWindowDpiSafe(owner);
    int w = Scale(712, dpi);
    int h = Scale(535, dpi);
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    auto* st = new SettingsState();
    st->ctx = &ctx;
    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_DLGMODALFRAME,
        kSettingsClass,
        Localizer::TranslateW("设置").c_str(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, w, h,
        owner, nullptr, ctx.hInstance, st);
    if (hwnd && ctx.beginExclusive) ctx.beginExclusive(hwnd);
}

} // namespace bili::ui
