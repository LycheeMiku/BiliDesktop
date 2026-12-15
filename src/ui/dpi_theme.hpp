#pragma once

#include <windows.h>
#include <commctrl.h>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace bili::ui {

inline constexpr UINT WM_APP_INVOKE = WM_APP + 100;
inline constexpr UINT WM_APP_TRAY   = WM_APP + 101;
inline constexpr UINT WM_APP_ACTIVATE_INSTANCE = WM_APP + 102;

void InitCommonControlsV6();
UINT GetWindowDpiSafe(HWND hwnd);
int Scale(int px, UINT dpi);

struct UiFonts {
    HFONT regular = nullptr;
    HFONT bold = nullptr;
    HFONT title = nullptr;
    HFONT subtitle = nullptr;
    UINT dpi = 96;

    void CreateForDpi(UINT newDpi);
    void Destroy();
    ~UiFonts() { Destroy(); }
};

void PostUiTask(HWND hwnd, std::function<void()> task);
bool HandleInvokeMessage(UINT msg, WPARAM wParam, LPARAM lParam);

void SetTextUtf8(HWND hwnd, const std::string& utf8);
std::string GetTextUtf8(HWND hwnd);
void SetFontAllChildren(HWND parent, HFONT font);
void EnableTabPageTheme(HWND hwnd);
bool PaintTabPageBackground(HWND hwnd, HDC hdc);
LRESULT HandleTabCtlColor(HDC hdc, HWND ctrl = nullptr, HWND mutedCtrl = nullptr);
void SetupComboDropHeight(HWND cb, int minVisible = 12);
void SetupGroupBox(HWND groupBox, bool onTabPage);
void EnsureChildrenClipSiblings(HWND parent);
int MeasureTextWidth(HWND ctrl, UINT dpi);
int MeasureButtonWidth(HWND btn, UINT dpi, int minPx = 74, int extraPx = 24);
int MeasureCheckboxWidth(HWND cb, UINT dpi, int minPx = 80);
HWND CreateTooltip(HWND parent, HWND control, const std::string& textUtf8);
void SetEditCueBanner(HWND edit, const std::string& placeholderUtf8);
void EnableEnterSubmit(HWND edit, std::function<void()> onEnter);

std::optional<std::string> PickFolderDialog(HWND owner, const std::string& titleUtf8, const std::string& initialDirUtf8 = "");
std::optional<std::string> PickSaveFileDialog(HWND owner, const std::string& titleUtf8, const std::string& initialDirUtf8,
                                              const std::string& defaultFileNameUtf8, const std::vector<std::pair<std::string, std::string>>& filters,
                                              const std::string& defaultExtUtf8);

void ShowInfoDialog(HWND owner, const std::string& titleUtf8, const std::string& messageUtf8, bool isError = false);
bool ShowConfirmDialog(HWND owner, const std::string& titleUtf8, const std::string& mainInstructionUtf8, const std::string& contentUtf8 = "");

enum class BackupRemoveChoice { Cancel, KeepFiles, DeleteFiles };
BackupRemoveChoice ShowBackupRemovalDialog(HWND owner, size_t count);

HBITMAP DecodeImageToBitmap(const std::vector<uint8_t>& imageBytes, int targetW, int targetH);
HBITMAP CreateQrBitmap(const std::string& url, int pixelSize);

void OpenUrlInBrowser(const std::string& url);
void OpenPathInExplorer(const std::string& path, bool selectFile = false);

void RegisterClassOnce(HINSTANCE hInst, const wchar_t* className, WNDPROC proc, HBRUSH bg = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));

} // namespace bili::ui
