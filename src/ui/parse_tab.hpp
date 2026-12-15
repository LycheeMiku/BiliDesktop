#pragma once

#include "core/bili_api.hpp"
#include "core/media_download.hpp"
#include "ui/app_context.hpp"
#include "ui/audio_options_panel.hpp"
#include "ui/batch_view.hpp"
#include "ui/dpi_theme.hpp"
#include <windows.h>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bili::ui {

class ParseTab {
public:
    explicit ParseTab(AppContext& ctx);
    ~ParseTab();

    HWND Create(HWND parent);
    HWND Hwnd() const { return hwnd_; }
    void ParseInput(const std::string& input);
    void ReparseCurrent();
    void RefreshLabels();
    void UpdateFont(const UiFonts& fonts);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout();
    void ShowResults(bool show);
    void ShowBatchMode(bool show, const std::string& title = "");
    void StartParse(const std::string& rawInput, int preferredPage = -1);
    void LoadStreamsForPage(int pageIndex);
    void PopulateQualityCombos();
    void PopulateCodecComboForSelectedQuality();
    void ProbeSelectedSize();
    void StartSingleDownload();
    void OpenBatchParts();
    void OpenCollectionBatch();
    void UpdateDownloadButtons();
    std::optional<VideoStream> SelectedVideoStream() const;
    std::optional<AudioStream> SelectedAudioStream() const;

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    UiFonts fonts_;
    UINT dpi_ = 96;

    // Parse form controls
    HWND editInput_ = nullptr;
    HWND btnParse_ = nullptr;
    HWND lblEmpty_ = nullptr;
    HWND lblTitle_ = nullptr;
    HWND lblPage_ = nullptr;
    HWND cbPages_ = nullptr;
    HWND lblQuality_ = nullptr;
    HWND cbQualities_ = nullptr;
    HWND lblCodec_ = nullptr;
    HWND cbCodecs_ = nullptr;
    HWND lblAudio_ = nullptr;
    HWND cbAudios_ = nullptr;
    HWND lblSize_ = nullptr;
    HWND lblProcess_ = nullptr;
    HWND cbProcess_ = nullptr;
    HWND lblMode_ = nullptr;
    HWND cbMode_ = nullptr;
    AudioOptionsPanel audioOpts_;
    HWND btnDownload_ = nullptr;
    HWND btnBatch_ = nullptr;
    HWND btnCollection_ = nullptr;

    // Batch sub-view
    HWND btnBack_ = nullptr;
    HWND lblBatchTitle_ = nullptr;
    std::unique_ptr<BatchView> batchView_;
    bool inBatchMode_ = false;
    bool hasResults_ = false;

    std::string lastInput_;
    std::optional<VideoInfo> currentVideo_;
    MediaStreams currentStreams_;
    int64_t parsedSessionVersion_ = 0;
    std::vector<int> uniqueQualities_;
    std::vector<VideoStream> filteredVideos_;
    std::atomic<int> parseGen_{0};
    std::atomic<int> sizeGen_{0};
    std::shared_ptr<std::atomic<bool>> sizeCancel_;
};

} // namespace bili::ui
