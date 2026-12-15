#include "ui/dpi_theme.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"

#include <qrcodegen.hpp>
#include <shellapi.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <vsstyle.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>

using Microsoft::WRL::ComPtr;

namespace bili::ui {

void InitCommonControlsV6() {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_WIN95_CLASSES | ICC_TAB_CLASSES | ICC_LISTVIEW_CLASSES |
                ICC_DATE_CLASSES | ICC_LINK_CLASS | ICC_PROGRESS_CLASS |
                ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_COOL_CLASSES;
    InitCommonControlsEx(&icc);
}

UINT GetWindowDpiSafe(HWND hwnd) {
    if (hwnd) {
        UINT dpi = GetDpiForWindow(hwnd);
        if (dpi >= 96) return dpi;
    }
    return 96;
}

int Scale(int px, UINT dpi) {
    return MulDiv(px, static_cast<int>(dpi), 96);
}

void UiFonts::CreateForDpi(UINT newDpi) {
    Destroy();
    dpi = newDpi < 96 ? 96 : newDpi;
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi)) {
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    }
    LOGFONTW lf = ncm.lfMessageFont;
    if (lf.lfFaceName[0] == L'\0') wcscpy_s(lf.lfFaceName, L"Segoe UI");
    if (lf.lfHeight == 0) lf.lfHeight = -Scale(12, dpi);
    regular = CreateFontIndirectW(&lf);

    LOGFONTW lfb = lf;
    lfb.lfWeight = FW_SEMIBOLD;
    bold = CreateFontIndirectW(&lfb);

    LOGFONTW lft = lf;
    lft.lfWeight = FW_SEMIBOLD;
    lft.lfHeight = -Scale(20, dpi);
    title = CreateFontIndirectW(&lft);

    LOGFONTW lfs = lf;
    lfs.lfWeight = FW_SEMIBOLD;
    lfs.lfHeight = -Scale(15, dpi);
    subtitle = CreateFontIndirectW(&lfs);
}

void UiFonts::Destroy() {
    if (regular) { DeleteObject(regular); regular = nullptr; }
    if (bold) { DeleteObject(bold); bold = nullptr; }
    if (title) { DeleteObject(title); title = nullptr; }
    if (subtitle) { DeleteObject(subtitle); subtitle = nullptr; }
}

void PostUiTask(HWND hwnd, std::function<void()> task) {
    if (!hwnd || !IsWindow(hwnd)) return;
    auto* ptr = new std::function<void()>(std::move(task));
    if (!PostMessageW(hwnd, WM_APP_INVOKE, 0, reinterpret_cast<LPARAM>(ptr))) {
        delete ptr;
    }
}

bool HandleInvokeMessage(UINT msg, WPARAM, LPARAM lParam) {
    if (msg != WM_APP_INVOKE) return false;
    auto* ptr = reinterpret_cast<std::function<void()>*>(lParam);
    if (ptr) {
        std::unique_ptr<std::function<void()>> guard(ptr);
        if (*guard) (*guard)();
    }
    return true;
}

void SetTextUtf8(HWND hwnd, const std::string& utf8) {
    if (!hwnd) return;
    std::wstring w = ToWide(utf8);
    SetWindowTextW(hwnd, w.c_str());
}

std::string GetTextUtf8(HWND hwnd) {
    if (!hwnd) return {};
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
    buf.resize(static_cast<size_t>(std::max(0, copied)));
    return ToUtf8(buf);
}

void SetFontAllChildren(HWND parent, HFONT font) {
    if (!parent || !font) return;
    EnumChildWindows(parent, [](HWND child, LPARAM lp) -> BOOL {
        SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(lp), TRUE);
        return TRUE;
    }, reinterpret_cast<LPARAM>(font));
}

void EnableTabPageTheme(HWND hwnd) {
    if (!hwnd) return;
    EnableThemeDialogTexture(hwnd, ETDT_ENABLETAB);
}

bool PaintTabPageBackground(HWND hwnd, HDC hdc) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    HTHEME theme = OpenThemeData(hwnd, L"TAB");
    if (theme) {
        DrawThemeBackground(theme, hdc, TABP_BODY, 0, &rc, nullptr);
        CloseThemeData(theme);
        return true;
    }
    FillRect(hdc, &rc, GetSysColorBrush(COLOR_WINDOW));
    return true;
}

LRESULT HandleTabCtlColor(HDC hdc, HWND ctrl, HWND mutedCtrl) {
    SetBkMode(hdc, OPAQUE);
    SetBkColor(hdc, GetSysColor(COLOR_WINDOW));
    if (mutedCtrl && ctrl == mutedCtrl) {
        SetTextColor(hdc, RGB(110, 110, 110));
    } else {
        SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
    }
    return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
}

void SetupComboDropHeight(HWND cb, int minVisible) {
    if (!cb) return;
    SendMessageW(cb, CB_SETMINVISIBLE, static_cast<WPARAM>(minVisible), 0);
}

namespace {
LRESULT CALLBACK GroupBoxSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR dwRefData) {
    bool onTab = (dwRefData != 0);
    if (msg == WM_ERASEBKGND) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        if (onTab) {
            PaintTabPageBackground(hwnd, hdc);
        } else {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, GetSysColorBrush(COLOR_BTNFACE));
        }
        return 1;
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, GroupBoxSubclassProc, 2);
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}
} // namespace

void SetupGroupBox(HWND groupBox, bool onTabPage) {
    if (!groupBox) return;
    LONG_PTR st = GetWindowLongPtrW(groupBox, GWL_STYLE);
    SetWindowLongPtrW(groupBox, GWL_STYLE, st | WS_CLIPSIBLINGS);
    SetWindowSubclass(groupBox, GroupBoxSubclassProc, 2, onTabPage ? 1 : 0);
    SetWindowPos(groupBox, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void EnsureChildrenClipSiblings(HWND parent) {
    if (!parent) return;
    EnumChildWindows(parent, [](HWND child, LPARAM lp) -> BOOL {
        if (GetParent(child) == reinterpret_cast<HWND>(lp)) {
            LONG_PTR st = GetWindowLongPtrW(child, GWL_STYLE);
            if (!(st & WS_CLIPSIBLINGS)) {
                SetWindowLongPtrW(child, GWL_STYLE, st | WS_CLIPSIBLINGS);
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(parent));
}

int MeasureTextWidth(HWND ctrl, UINT dpi) {
    if (!ctrl) return 0;
    int len = GetWindowTextLengthW(ctrl);
    if (len <= 0) return 0;
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    int copied = GetWindowTextW(ctrl, text.data(), len + 1);
    text.resize(static_cast<size_t>(std::max(0, copied)));

    HDC hdc = GetDC(ctrl);
    if (!hdc) return Scale(static_cast<int>(text.size()) * 8, dpi);
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(ctrl, WM_GETFONT, 0, 0));
    HGDIOBJ old = font ? SelectObject(hdc, font) : nullptr;
    SIZE sz{};
    GetTextExtentPoint32W(hdc, text.c_str(), static_cast<int>(text.size()), &sz);
    if (old) SelectObject(hdc, old);
    ReleaseDC(ctrl, hdc);
    return sz.cx;
}

int MeasureButtonWidth(HWND btn, UINT dpi, int minPx, int extraPx) {
    return std::max(Scale(minPx, dpi), MeasureTextWidth(btn, dpi) + Scale(extraPx, dpi));
}

int MeasureCheckboxWidth(HWND cb, UINT dpi, int minPx) {
    return std::max(Scale(minPx, dpi), MeasureTextWidth(cb, dpi) + Scale(26, dpi));
}

HWND CreateTooltip(HWND parent, HWND control, const std::string& textUtf8) {
    HWND tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                               WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                               CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                               parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!tip) return nullptr;
    std::wstring w = ToWide(textUtf8);
    TTTOOLINFOW ti{};
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = parent;
    ti.uId = reinterpret_cast<UINT_PTR>(control);
    ti.lpszText = w.data();
    SendMessageW(tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
    SendMessageW(tip, TTM_SETMAXTIPWIDTH, 0, 360);
    return tip;
}

void SetEditCueBanner(HWND edit, const std::string& placeholderUtf8) {
    if (!edit) return;
    std::wstring w = ToWide(placeholderUtf8);
    SendMessageW(edit, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(w.c_str()));
}

namespace {
struct EnterHook {
    std::function<void()> cb;
};
LRESULT CALLBACK EnterEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR dwRefData) {
    auto* hook = reinterpret_cast<EnterHook*>(dwRefData);
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        if (hook && hook->cb) hook->cb();
        return 0;
    }
    if (msg == WM_CHAR && wParam == VK_RETURN) return 0; // suppress beep
    if (msg == WM_NCDESTROY) {
        delete hook;
        RemoveWindowSubclass(hwnd, EnterEditSubclassProc, 1);
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}
} // namespace

void EnableEnterSubmit(HWND edit, std::function<void()> onEnter) {
    if (!edit) return;
    auto* hook = new EnterHook{std::move(onEnter)};
    SetWindowSubclass(edit, EnterEditSubclassProc, 1, reinterpret_cast<DWORD_PTR>(hook));
}

std::optional<std::string> PickFolderDialog(HWND owner, const std::string& titleUtf8, const std::string& initialDirUtf8) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return std::nullopt;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    std::wstring titleW = ToWide(titleUtf8);
    dlg->SetTitle(titleW.c_str());
    if (!initialDirUtf8.empty()) {
        std::wstring dirW = ToWide(initialDirUtf8);
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(dirW.c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
            dlg->SetFolder(folder.Get());
        }
    }
    if (FAILED(dlg->Show(owner))) return std::nullopt;
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return std::nullopt;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return std::nullopt;
    std::string out = ToUtf8(path);
    CoTaskMemFree(path);
    return out;
}

std::optional<std::string> PickSaveFileDialog(
    HWND owner, const std::string& titleUtf8, const std::string& initialDirUtf8,
    const std::string& defaultFileNameUtf8, const std::vector<std::pair<std::string, std::string>>& filters,
    const std::string& defaultExtUtf8) {
    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return std::nullopt;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST);
    std::wstring titleW = ToWide(titleUtf8);
    dlg->SetTitle(titleW.c_str());
    if (!defaultFileNameUtf8.empty()) dlg->SetFileName(ToWide(defaultFileNameUtf8).c_str());
    if (!defaultExtUtf8.empty()) dlg->SetDefaultExtension(ToWide(defaultExtUtf8).c_str());
    if (!initialDirUtf8.empty()) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(ToWide(initialDirUtf8).c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
            dlg->SetFolder(folder.Get());
        }
    }
    std::vector<std::pair<std::wstring, std::wstring>> wideFilters;
    std::vector<COMDLG_FILTERSPEC> specs;
    for (const auto& [name, spec] : filters) {
        wideFilters.emplace_back(ToWide(name), ToWide(spec));
    }
    for (const auto& [wn, ws] : wideFilters) {
        specs.push_back({wn.c_str(), ws.c_str()});
    }
    if (!specs.empty()) dlg->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());

    if (FAILED(dlg->Show(owner))) return std::nullopt;
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return std::nullopt;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return std::nullopt;
    std::string out = ToUtf8(path);
    CoTaskMemFree(path);
    return out;
}

void ShowInfoDialog(HWND owner, const std::string& titleUtf8, const std::string& messageUtf8, bool isError) {
    std::wstring titleW = ToWide(titleUtf8);
    std::wstring msgW = ToWide(messageUtf8);
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = owner;
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    cfg.dwCommonButtons = TDCBF_OK_BUTTON;
    cfg.pszWindowTitle = titleW.c_str();
    cfg.pszMainIcon = isError ? TD_ERROR_ICON : TD_INFORMATION_ICON;
    cfg.pszContent = msgW.c_str();
    if (FAILED(TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr))) {
        MessageBoxW(owner, msgW.c_str(), titleW.c_str(), MB_OK | (isError ? MB_ICONERROR : MB_ICONINFORMATION));
    }
}

bool ShowConfirmDialog(HWND owner, const std::string& titleUtf8, const std::string& mainInstructionUtf8, const std::string& contentUtf8) {
    std::wstring titleW = ToWide(titleUtf8);
    std::wstring mainW = ToWide(mainInstructionUtf8);
    std::wstring contentW = ToWide(contentUtf8);
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = owner;
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    cfg.dwCommonButtons = TDCBF_YES_BUTTON | TDCBF_NO_BUTTON;
    cfg.nDefaultButton = IDNO;
    cfg.pszWindowTitle = titleW.c_str();
    cfg.pszMainIcon = TD_WARNING_ICON;
    cfg.pszMainInstruction = mainW.c_str();
    if (!contentW.empty()) cfg.pszContent = contentW.c_str();
    int btn = IDNO;
    if (SUCCEEDED(TaskDialogIndirect(&cfg, &btn, nullptr, nullptr))) {
        return btn == IDYES;
    }
    return MessageBoxW(owner, (mainW + (contentW.empty() ? L"" : L"\n\n" + contentW)).c_str(), titleW.c_str(), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

BackupRemoveChoice ShowBackupRemovalDialog(HWND owner, size_t count) {
    std::string countStr = std::to_string(count);
    std::string title = Localizer::Translate("删除备份规则");
    std::string step1 = Localizer::Format("确定删除所选的 {0} 条备份规则？", {countStr});
    if (!ShowConfirmDialog(owner, title, step1)) return BackupRemoveChoice::Cancel;

    std::wstring titleW = ToWide(title);
    std::wstring mainW = Localizer::FormatW("将停止所选的 {0} 条规则，不再添加任务，并取消其等待中和正在进行的下载。请选择对已下载文件的处理方式。", {countStr});
    std::wstring contentW = Localizer::TranslateW("删除文件会永久删除这些规则记录的备份文件，包括曾经匹配的手动下载文件；其他规则可能也在使用这些文件。");
    std::wstring keepW = Localizer::TranslateW("取消下载并保留文件");
    std::wstring delW = Localizer::TranslateW("取消下载并删除文件");

    TASKDIALOG_BUTTON buttons[] = {
        {101, keepW.c_str()},
        {102, delW.c_str()},
    };
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = owner;
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_COMMAND_LINKS | TDF_POSITION_RELATIVE_TO_WINDOW;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = titleW.c_str();
    cfg.pszMainIcon = TD_WARNING_ICON;
    cfg.pszMainInstruction = mainW.c_str();
    cfg.pszContent = contentW.c_str();
    cfg.cButtons = 2;
    cfg.pButtons = buttons;
    cfg.nDefaultButton = 101;

    int chosen = IDCANCEL;
    if (SUCCEEDED(TaskDialogIndirect(&cfg, &chosen, nullptr, nullptr))) {
        if (chosen == 101) return BackupRemoveChoice::KeepFiles;
        if (chosen == 102) return BackupRemoveChoice::DeleteFiles;
    }
    return BackupRemoveChoice::Cancel;
}

HBITMAP DecodeImageToBitmap(const std::vector<uint8_t>& imageBytes, int targetW, int targetH) {
    if (imageBytes.empty() || targetW <= 0 || targetH <= 0) return nullptr;

    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool needUninit = SUCCEEDED(comHr);
    struct ComGuard {
        bool uninit;
        ~ComGuard() { if (uninit) CoUninitialize(); }
    } comGuard{needUninit};

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return nullptr;

    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream))) return nullptr;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(imageBytes.data()), static_cast<DWORD>(imageBytes.size())))) return nullptr;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) return nullptr;

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return nullptr;

    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(factory->CreateBitmapScaler(&scaler))) return nullptr;
    if (FAILED(scaler->Initialize(frame.Get(), static_cast<UINT>(targetW), static_cast<UINT>(targetH), WICBitmapInterpolationModeFant))) return nullptr;

    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv))) return nullptr;
    if (FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return nullptr;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = targetW;
    bmi.bmiHeader.biHeight = -targetH; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBmp || !bits) return nullptr;

    UINT stride = static_cast<UINT>(targetW * 4);
    if (FAILED(conv->CopyPixels(nullptr, stride, stride * static_cast<UINT>(targetH), static_cast<BYTE*>(bits)))) {
        DeleteObject(hBmp);
        return nullptr;
    }
    auto* pixels = static_cast<uint32_t*>(bits);
    size_t count = static_cast<size_t>(targetW) * static_cast<size_t>(targetH);
    for (size_t i = 0; i < count; ++i) {
        pixels[i] |= 0xFF000000u;
    }
    return hBmp;
}

HBITMAP CreateQrBitmap(const std::string& url, int pixelSize) {
    if (url.empty() || pixelSize < 32) return nullptr;
    auto qr = qrcodegen::QrCode::encodeText(url.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
    int modules = qr.getSize();
    int border = 4;
    int total = modules + border * 2;
    int scale = std::max(1, pixelSize / total);
    int dim = total * scale;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dim;
    bmi.bmiHeader.biHeight = -dim;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBmp || !bits) return nullptr;

    auto* px = static_cast<uint32_t*>(bits);
    std::fill(px, px + dim * dim, 0xFFFFFFFFu);

    for (int y = 0; y < modules; ++y) {
        for (int x = 0; x < modules; ++x) {
            if (!qr.getModule(x, y)) continue;
            int px0 = (x + border) * scale;
            int py0 = (y + border) * scale;
            for (int dy = 0; dy < scale; ++dy) {
                for (int dx = 0; dx < scale; ++dx) {
                    px[(py0 + dy) * dim + (px0 + dx)] = 0xFF000000u;
                }
            }
        }
    }
    return hBmp;
}

void OpenUrlInBrowser(const std::string& url) {
    auto w = ToWide(url);
    auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (r <= 32) throw std::runtime_error("ShellExecute failed (" + std::to_string(r) + ")");
}

void OpenPathInExplorer(const std::string& path, bool selectFile) {
    if (selectFile) {
        std::wstring args = L"/select,\"" + ToWide(path) + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        auto w = ToWide(path);
        ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void RegisterClassOnce(HINSTANCE hInst, const wchar_t* className, WNDPROC proc, HBRUSH bg) {
    static std::mutex mu;
    static std::set<std::wstring> registered;
    std::lock_guard lock(mu);
    if (!registered.insert(className).second) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = bg;
    wc.lpszClassName = className;
    RegisterClassExW(&wc);
}

} // namespace bili::ui
