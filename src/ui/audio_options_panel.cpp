#include "ui/audio_options_panel.hpp"
#include "core/localizer.hpp"
#include "ui/dpi_theme.hpp"

namespace bili::ui {

void AudioOptionsPanel::Create(HWND parent, HINSTANCE hInst, HFONT font) {
    group_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_CLIPSIBLINGS | BS_GROUPBOX, 0, 0, 100, 50, parent, nullptr, hInst, nullptr);
    cbCover_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | BS_AUTOCHECKBOX, 0, 0, 120, 22, parent, nullptr, hInst, nullptr);
    cbArtist_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | BS_AUTOCHECKBOX, 0, 0, 120, 22, parent, nullptr, hInst, nullptr);
    cbTitle_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | BS_AUTOCHECKBOX, 0, 0, 180, 22, parent, nullptr, hInst, nullptr);
    cbAlbum_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | BS_AUTOCHECKBOX, 0, 0, 180, 22, parent, nullptr, hInst, nullptr);
    for (HWND h : {group_, cbCover_, cbArtist_, cbTitle_, cbAlbum_}) {
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    SetupGroupBox(group_, true);
    RefreshLabels();
    SetVisible(false);
}

int AudioOptionsPanel::PreferredHeight(UINT dpi) const {
    return visible_ ? Scale(78, dpi) : 0;
}

void AudioOptionsPanel::Layout(int x, int y, int width, UINT dpi) {
    if (!group_) return;
    int h = Scale(76, dpi);
    SetWindowPos(group_, HWND_BOTTOM, x, y, width, h, SWP_NOACTIVATE);
    int pad = Scale(12, dpi);
    int ch = Scale(22, dpi);
    int gap = Scale(10, dpi);
    HWND boxes[4] = {cbCover_, cbArtist_, cbTitle_, cbAlbum_};
    int cx = x + pad;
    int cy = y + Scale(22, dpi);
    int maxRight = x + width - pad;
    for (HWND b : boxes) {
        int bw = MeasureCheckboxWidth(b, dpi, 96);
        if (cx > x + pad && cx + bw > maxRight) {
            cx = x + pad;
            cy += ch + Scale(4, dpi);
        }
        MoveWindow(b, cx, cy, std::min(bw, maxRight - cx), ch, TRUE);
        cx += bw + gap;
    }
}

void AudioOptionsPanel::SetVisible(bool visible) {
    visible_ = visible;
    int cmd = visible ? SW_SHOW : SW_HIDE;
    for (HWND h : {group_, cbCover_, cbArtist_, cbTitle_, cbAlbum_}) {
        if (h) ShowWindow(h, cmd);
    }
}

void AudioOptionsPanel::RefreshLabels() {
    SetTextUtf8(group_, Localizer::Translate("音频封面与元数据"));
    SetTextUtf8(cbCover_, Localizer::Translate("嵌入视频封面"));
    SetTextUtf8(cbArtist_, Localizer::Translate("UP 主作为歌手"));
    SetTextUtf8(cbTitle_, Localizer::Translate("视频或分 P 名称作为歌曲名"));
    SetTextUtf8(cbAlbum_, Localizer::Translate("合集或视频标题作为专辑名"));
}

AudioMetadataOptions AudioOptionsPanel::ReadOptions() const {
    AudioMetadataOptions o;
    o.embedCover = SendMessageW(cbCover_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    o.artist = SendMessageW(cbArtist_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    o.title = SendMessageW(cbTitle_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    o.album = SendMessageW(cbAlbum_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    return o;
}

} // namespace bili::ui
