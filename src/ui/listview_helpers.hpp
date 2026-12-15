#pragma once

#include <windows.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <string>
#include <vector>

namespace bili::ui {

void SetupReportListView(HWND lv, bool withCheckboxes = false, bool multiSelect = false);
void EnableHeaderCheckbox(HWND lv);
bool GetHeaderCheckbox(HWND lv);
void SetHeaderCheckbox(HWND lv, bool checked);
void SyncHeaderCheckboxFromRows(HWND lv);
void SetAllRowCheckboxes(HWND lv, bool checked);

void AddListViewColumn(HWND lv, int idx, const std::string& titleUtf8, int widthPx, int fmt = LVCFMT_LEFT);
void SetListViewColumnText(HWND lv, int idx, const std::string& titleUtf8);
int InsertListViewRow(HWND lv, int index, const std::vector<std::string>& cols, LPARAM lParam = 0, bool checked = false);
void UpdateListViewRow(HWND lv, int index, const std::vector<std::string>& cols);
std::vector<int> GetCheckedOrSelectedIndices(HWND lv);
int GetSelectedIndex(HWND lv);

void DrawThemedProgressCell(HDC hdc, const RECT& cellRect, double percent, HTHEME progressTheme);

} // namespace bili::ui
