#include "ui/listview_helpers.hpp"
#include "core/utf8.hpp"

#include <vsstyle.h>
#include <algorithm>

namespace bili::ui {

void SetupReportListView(HWND lv, bool withCheckboxes, bool multiSelect) {
    DWORD ex = LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP;
    if (withCheckboxes) ex |= LVS_EX_CHECKBOXES;
    ListView_SetExtendedListViewStyle(lv, ex);
    if (!multiSelect) {
        LONG_PTR st = GetWindowLongPtrW(lv, GWL_STYLE);
        SetWindowLongPtrW(lv, GWL_STYLE, st | LVS_SINGLESEL);
    }
    SetWindowTheme(lv, L"Explorer", nullptr);
}

void EnableHeaderCheckbox(HWND lv) {
    HWND hdr = ListView_GetHeader(lv);
    if (!hdr) return;
    LONG_PTR style = GetWindowLongPtrW(hdr, GWL_STYLE);
    SetWindowLongPtrW(hdr, GWL_STYLE, style | HDS_CHECKBOXES);
    HDITEMW item{};
    item.mask = HDI_FORMAT;
    if (Header_GetItem(hdr, 0, &item)) {
        item.fmt |= HDF_CHECKBOX;
        item.fmt &= ~HDF_CHECKED;
        Header_SetItem(hdr, 0, &item);
    }
}

bool GetHeaderCheckbox(HWND lv) {
    HWND hdr = ListView_GetHeader(lv);
    if (!hdr) return false;
    HDITEMW item{};
    item.mask = HDI_FORMAT;
    if (!Header_GetItem(hdr, 0, &item)) return false;
    return (item.fmt & HDF_CHECKED) != 0;
}

void SetHeaderCheckbox(HWND lv, bool checked) {
    HWND hdr = ListView_GetHeader(lv);
    if (!hdr) return;
    HDITEMW item{};
    item.mask = HDI_FORMAT;
    if (!Header_GetItem(hdr, 0, &item)) return;
    if (checked) item.fmt |= HDF_CHECKED;
    else item.fmt &= ~HDF_CHECKED;
    Header_SetItem(hdr, 0, &item);
}

void SyncHeaderCheckboxFromRows(HWND lv) {
    int count = ListView_GetItemCount(lv);
    bool allChecked = (count > 0);
    for (int i = 0; i < count; ++i) {
        if (!ListView_GetCheckState(lv, i)) { allChecked = false; break; }
    }
    SetHeaderCheckbox(lv, allChecked);
}

void SetAllRowCheckboxes(HWND lv, bool checked) {
    int count = ListView_GetItemCount(lv);
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0);
    for (int i = 0; i < count; ++i) {
        ListView_SetCheckState(lv, i, checked ? TRUE : FALSE);
    }
    SetHeaderCheckbox(lv, checked && count > 0);
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(lv, nullptr, FALSE);
}

void AddListViewColumn(HWND lv, int idx, const std::string& titleUtf8, int widthPx, int fmt) {
    std::wstring w = ToWide(titleUtf8);
    LVCOLUMNW col{};
    col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    col.fmt = fmt;
    col.cx = widthPx;
    col.pszText = w.data();
    ListView_InsertColumn(lv, idx, &col);
}

void SetListViewColumnText(HWND lv, int idx, const std::string& titleUtf8) {
    std::wstring w = ToWide(titleUtf8);
    LVCOLUMNW col{};
    col.mask = LVCF_TEXT;
    col.pszText = w.data();
    ListView_SetColumn(lv, idx, &col);
}

int InsertListViewRow(HWND lv, int index, const std::vector<std::string>& cols, LPARAM lParam, bool checked) {
    std::wstring first = cols.empty() ? L"" : ToWide(cols[0]);
    LVITEMW item{};
    item.mask = LVIF_TEXT | LVIF_PARAM;
    item.iItem = index;
    item.iSubItem = 0;
    item.pszText = first.data();
    item.lParam = lParam;
    int inserted = ListView_InsertItem(lv, &item);
    if (inserted >= 0) {
        for (size_t c = 1; c < cols.size(); ++c) {
            std::wstring w = ToWide(cols[c]);
            ListView_SetItemText(lv, inserted, static_cast<int>(c), w.data());
        }
        if (checked) ListView_SetCheckState(lv, inserted, TRUE);
    }
    return inserted;
}

void UpdateListViewRow(HWND lv, int index, const std::vector<std::string>& cols) {
    for (size_t c = 0; c < cols.size(); ++c) {
        std::wstring w = ToWide(cols[c]);
        wchar_t cur[512]{};
        ListView_GetItemText(lv, index, static_cast<int>(c), cur, 512);
        if (w != cur) {
            ListView_SetItemText(lv, index, static_cast<int>(c), w.data());
        }
    }
}

std::vector<int> GetCheckedOrSelectedIndices(HWND lv) {
    std::vector<int> out;
    int count = ListView_GetItemCount(lv);
    for (int i = 0; i < count; ++i) {
        if (ListView_GetCheckState(lv, i)) out.push_back(i);
    }
    if (!out.empty()) return out;
    int sel = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
    while (sel >= 0) {
        out.push_back(sel);
        sel = ListView_GetNextItem(lv, sel, LVNI_SELECTED);
    }
    return out;
}

int GetSelectedIndex(HWND lv) {
    return ListView_GetNextItem(lv, -1, LVNI_SELECTED);
}

void DrawThemedProgressCell(HDC hdc, const RECT& cellRect, double percent, HTHEME progressTheme) {
    RECT rc = cellRect;
    InflateRect(&rc, -4, -3);
    if (rc.right <= rc.left + 4 || rc.bottom <= rc.top + 4) return;
    double clamped = std::clamp(percent, 0.0, 100.0);
    int fillW = static_cast<int>((rc.right - rc.left) * clamped / 100.0);

    if (progressTheme) {
        DrawThemeBackground(progressTheme, hdc, PP_BAR, 0, &rc, nullptr);
        if (fillW > 0) {
            RECT fill = rc;
            fill.right = fill.left + fillW;
            DrawThemeBackground(progressTheme, hdc, PP_FILL, PBFS_NORMAL, &fill, nullptr);
        }
    } else {
        HBRUSH bg = CreateSolidBrush(RGB(230, 230, 230));
        FillRect(hdc, &rc, bg);
        DeleteObject(bg);
        FrameRect(hdc, &rc, GetSysColorBrush(COLOR_BTNSHADOW));
        if (fillW > 2) {
            RECT fill = rc;
            fill.left += 1; fill.top += 1; fill.bottom -= 1;
            fill.right = std::min(rc.right - 1, rc.left + fillW);
            HBRUSH fg = CreateSolidBrush(RGB(6, 176, 37));
            FillRect(hdc, &fill, fg);
            DeleteObject(fg);
        }
    }
}

} // namespace bili::ui
