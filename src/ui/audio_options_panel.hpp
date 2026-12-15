#pragma once

#include "core/audio_metadata.hpp"
#include <windows.h>

namespace bili::ui {

class AudioOptionsPanel {
public:
    void Create(HWND parent, HINSTANCE hInst, HFONT font);
    void Layout(int x, int y, int width, UINT dpi);
    int PreferredHeight(UINT dpi) const;
    void SetVisible(bool visible);
    bool IsVisible() const { return visible_; }
    void RefreshLabels();
    AudioMetadataOptions ReadOptions() const;

private:
    HWND group_ = nullptr;
    HWND cbCover_ = nullptr;
    HWND cbArtist_ = nullptr;
    HWND cbTitle_ = nullptr;
    HWND cbAlbum_ = nullptr;
    bool visible_ = false;
};

} // namespace bili::ui
