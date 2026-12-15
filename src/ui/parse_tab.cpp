#include "ui/parse_tab.hpp"
#include "core/download_naming.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"

#include <cstdio>
#include <set>
#include <thread>

namespace bili::ui {

namespace {
constexpr const wchar_t* kParseTabClass = L"BiliDesktopParseTab";
enum {
    IDC_INPUT = 2001,
    IDC_PARSE,
    IDC_PAGES,
    IDC_QUALITIES,
    IDC_CODECS,
    IDC_AUDIOS,
    IDC_PROCESS,
    IDC_MODE,
    IDC_DOWNLOAD,
    IDC_BATCH,
    IDC_COLLECTION,
    IDC_BACK,
};
} // namespace

ParseTab::ParseTab(AppContext& ctx) : ctx_(ctx) {}

ParseTab::~ParseTab() {
    ++parseGen_;
    ++sizeGen_;
    if (sizeCancel_) sizeCancel_->store(true);
}

HWND ParseTab::Create(HWND parent) {
    RegisterClassOnce(ctx_.hInstance, kParseTabClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    hwnd_ = CreateWindowExW(0, kParseTabClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 700, 460, parent, nullptr, ctx_.hInstance, this);
    return hwnd_;
}

LRESULT CALLBACK ParseTab::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ParseTab* self = reinterpret_cast<ParseTab*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<ParseTab*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ParseTab::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;
    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            fonts_.CreateForDpi(dpi_);

            editInput_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 400, 26, hwnd_, reinterpret_cast<HMENU>(IDC_INPUT), ctx_.hInstance, nullptr);
            btnParse_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_PARSE), ctx_.hInstance, nullptr);
            EnableEnterSubmit(editInput_, [this] { StartParse(GetTextUtf8(editInput_)); });

            lblEmpty_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTER, 0, 0, 400, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            lblTitle_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 500, 40, hwnd_, nullptr, ctx_.hInstance, nullptr);

            lblPage_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 100, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbPages_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 350, 240, hwnd_, reinterpret_cast<HMENU>(IDC_PAGES), ctx_.hInstance, nullptr);

            lblQuality_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 100, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbQualities_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 160, 220, hwnd_, reinterpret_cast<HMENU>(IDC_QUALITIES), ctx_.hInstance, nullptr);
            lblCodec_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 75, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbCodecs_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 220, 220, hwnd_, reinterpret_cast<HMENU>(IDC_CODECS), ctx_.hInstance, nullptr);

            lblAudio_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 100, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbAudios_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 380, 220, hwnd_, reinterpret_cast<HMENU>(IDC_AUDIOS), ctx_.hInstance, nullptr);

            lblSize_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 400, 22, hwnd_, nullptr, ctx_.hInstance, nullptr);

            lblProcess_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 100, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbProcess_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 320, 200, hwnd_, reinterpret_cast<HMENU>(IDC_PROCESS), ctx_.hInstance, nullptr);

            lblMode_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE, 0, 0, 100, 24, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbMode_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 200, 200, hwnd_, reinterpret_cast<HMENU>(IDC_MODE), ctx_.hInstance, nullptr);

            audioOpts_.Create(hwnd_, ctx_.hInstance, fonts_.regular);

            btnDownload_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_DEFPUSHBUTTON | WS_DISABLED, 0, 0, 110, 28, hwnd_, reinterpret_cast<HMENU>(IDC_DOWNLOAD), ctx_.hInstance, nullptr);
            btnBatch_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, 0, 0, 120, 28, hwnd_, reinterpret_cast<HMENU>(IDC_BATCH), ctx_.hInstance, nullptr);
            btnCollection_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, 0, 0, 120, 28, hwnd_, reinterpret_cast<HMENU>(IDC_COLLECTION), ctx_.hInstance, nullptr);

            btnBack_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 90, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BACK), ctx_.hInstance, nullptr);
            lblBatchTitle_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_CENTERIMAGE | SS_ENDELLIPSIS, 0, 0, 400, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            batchView_ = std::make_unique<BatchView>(ctx_);
            batchView_->Create(hwnd_);

            SetFontAllChildren(hwnd_, fonts_.regular);
            SendMessageW(lblTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.subtitle), TRUE);
            SendMessageW(lblBatchTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.bold), TRUE);
            for (HWND cb : {cbPages_, cbQualities_, cbCodecs_, cbAudios_, cbProcess_, cbMode_}) SetupComboDropHeight(cb);
            EnableTabPageTheme(hwnd_);

            RefreshLabels();
            ShowResults(false);
            ShowBatchMode(false);
            return 0;
        }
        case WM_SIZE:
            Layout();
            return 0;
        case WM_ERASEBKGND:
            return PaintTabPageBackground(hwnd_, reinterpret_cast<HDC>(wParam)) ? 1 : 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return HandleTabCtlColor(reinterpret_cast<HDC>(wParam), reinterpret_cast<HWND>(lParam), lblEmpty_);
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_PARSE && code == BN_CLICKED) {
                StartParse(GetTextUtf8(editInput_));
            } else if (id == IDC_PAGES && code == CBN_SELCHANGE) {
                int idx = static_cast<int>(SendMessageW(cbPages_, CB_GETCURSEL, 0, 0));
                if (idx >= 0) LoadStreamsForPage(idx);
            } else if (id == IDC_QUALITIES && code == CBN_SELCHANGE) {
                PopulateCodecComboForSelectedQuality();
                ProbeSelectedSize();
                UpdateDownloadButtons();
            } else if ((id == IDC_CODECS || id == IDC_AUDIOS) && code == CBN_SELCHANGE) {
                ProbeSelectedSize();
                UpdateDownloadButtons();
            } else if (id == IDC_MODE && code == CBN_SELCHANGE) {
                int mode = static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0));
                audioOpts_.SetVisible(hasResults_ && !inBatchMode_ && mode == 2);
                ProbeSelectedSize();
                UpdateDownloadButtons();
                Layout();
            } else if (id == IDC_DOWNLOAD && code == BN_CLICKED) {
                StartSingleDownload();
            } else if (id == IDC_BATCH && code == BN_CLICKED) {
                OpenBatchParts();
            } else if (id == IDC_COLLECTION && code == BN_CLICKED) {
                OpenCollectionBatch();
            } else if (id == IDC_BACK && code == BN_CLICKED) {
                ShowBatchMode(false);
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void ParseTab::UpdateFont(const UiFonts& fonts) {
    dpi_ = fonts.dpi;
    fonts_.CreateForDpi(dpi_);
    SetFontAllChildren(hwnd_, fonts_.regular);
    SendMessageW(lblTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.subtitle), TRUE);
    SendMessageW(lblBatchTitle_, WM_SETFONT, reinterpret_cast<WPARAM>(fonts_.bold), TRUE);
    if (batchView_) batchView_->UpdateFont(fonts_);
    Layout();
}

void ParseTab::RefreshLabels() {
    SetEditCueBanner(editInput_, Localizer::Translate("输入视频链接、BV 或 AV 号"));
    SetTextUtf8(btnParse_, Localizer::Translate("解析"));
    SetTextUtf8(lblEmpty_, Localizer::Translate("输入视频链接、BV 或 AV 号"));
    SetTextUtf8(lblPage_, Localizer::Translate("分 P"));
    SetTextUtf8(lblQuality_, Localizer::Translate("清晰度"));
    SetTextUtf8(lblCodec_, Localizer::Translate("编码"));
    SetTextUtf8(lblAudio_, Localizer::Translate("音质"));
    SetTextUtf8(lblProcess_, Localizer::Translate("视频处理"));
    SetTextUtf8(lblMode_, Localizer::Translate("下载内容"));
    SetTextUtf8(btnDownload_, Localizer::Translate("下载"));
    SetTextUtf8(btnBatch_, Localizer::Translate("批量下载分 P"));
    SetTextUtf8(btnCollection_, Localizer::Translate("批量下载合集"));
    SetTextUtf8(btnBack_, Localizer::Translate("返回"));

    int procSel = std::max(0, static_cast<int>(SendMessageW(cbProcess_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbProcess_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"直接复制（不转码）", "NVIDIA NVENC (H.264)", "Intel QSV (H.264)", "AMD AMF (H.264)", "软件转码 (libx264)"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbProcess_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbProcess_, CB_SETCURSEL, procSel, 0);

    int modeSel = std::max(0, static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbMode_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"音视频", "仅视频", "仅音频", "仅封面"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbMode_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbMode_, CB_SETCURSEL, modeSel, 0);

    audioOpts_.RefreshLabels();
    if (batchView_) batchView_->RefreshLabels();
    Layout();
}

void ParseTab::ShowResults(bool show) {
    hasResults_ = show;
    int formCmd = inBatchMode_ ? SW_HIDE : SW_SHOW;
    ShowWindow(editInput_, formCmd);
    ShowWindow(btnParse_, formCmd);
    ShowWindow(lblEmpty_, (!inBatchMode_ && !show) ? SW_SHOW : SW_HIDE);

    int resCmd = (!inBatchMode_ && show) ? SW_SHOW : SW_HIDE;
    for (HWND h : {lblTitle_, lblPage_, cbPages_, lblQuality_, cbQualities_, lblCodec_, cbCodecs_,
                   lblAudio_, cbAudios_, lblSize_, lblProcess_, cbProcess_, lblMode_, cbMode_,
                   btnDownload_, btnBatch_, btnCollection_}) {
        ShowWindow(h, resCmd);
    }
    int mode = static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0));
    audioOpts_.SetVisible(!inBatchMode_ && show && mode == 2);
    Layout();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void ParseTab::ShowBatchMode(bool show, const std::string& title) {
    inBatchMode_ = show;
    if (!title.empty()) SetTextUtf8(lblBatchTitle_, title);
    ShowWindow(btnBack_, show ? SW_SHOW : SW_HIDE);
    ShowWindow(lblBatchTitle_, show ? SW_SHOW : SW_HIDE);
    if (batchView_) ShowWindow(batchView_->Hwnd(), show ? SW_SHOW : SW_HIDE);
    ShowResults(hasResults_);
}

void ParseTab::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int gap = Scale(8, dpi_);
    int rowH = Scale(26, dpi_);

    if (inBatchMode_) {
        int backW = Scale(84, dpi_);
        MoveWindow(btnBack_, 0, 0, backW, rowH, TRUE);
        MoveWindow(lblBatchTitle_, backW + gap, 0, std::max(60, w - backW - gap), rowH, TRUE);
        if (batchView_) MoveWindow(batchView_->Hwnd(), 0, rowH + gap, w, std::max(100, h - rowH - gap), TRUE);
        return;
    }

    int parseW = Scale(96, dpi_);
    MoveWindow(editInput_, 0, 0, std::max(100, w - parseW - gap), rowH, TRUE);
    MoveWindow(btnParse_, w - parseW, 0, parseW, rowH, TRUE);

    int y = rowH + Scale(14, dpi_);
    MoveWindow(lblEmpty_, 0, y + std::max(0, (h - y) / 2 - Scale(20, dpi_)), w, Scale(28, dpi_), TRUE);

    int lblW = Scale(122, dpi_);
    MoveWindow(lblTitle_, 0, y, w, Scale(36, dpi_), TRUE);
    y += Scale(40, dpi_);

    MoveWindow(lblPage_, 0, y, lblW, rowH, TRUE);
    MoveWindow(cbPages_, lblW, y, std::min(Scale(500, dpi_), std::max(Scale(200, dpi_), w - lblW)), rowH, TRUE);
    y += rowH + gap;

    MoveWindow(lblQuality_, 0, y, lblW, rowH, TRUE);
    int qW = Scale(160, dpi_);
    int clW = std::max(Scale(56, dpi_), MeasureTextWidth(lblCodec_, dpi_) + Scale(8, dpi_));
    MoveWindow(cbQualities_, lblW, y, qW, rowH, TRUE);
    MoveWindow(lblCodec_, lblW + qW + Scale(12, dpi_), y, clW, rowH, TRUE);
    MoveWindow(cbCodecs_, lblW + qW + Scale(12, dpi_) + clW, y, Scale(230, dpi_), rowH, TRUE);
    y += rowH + gap;

    MoveWindow(lblAudio_, 0, y, lblW, rowH, TRUE);
    MoveWindow(cbAudios_, lblW, y, std::min(Scale(440, dpi_), std::max(Scale(200, dpi_), w - lblW)), rowH, TRUE);
    y += rowH + Scale(6, dpi_);

    MoveWindow(lblSize_, lblW, y, std::max(120, w - lblW), Scale(22, dpi_), TRUE);
    y += Scale(26, dpi_);

    MoveWindow(lblProcess_, 0, y, lblW, rowH, TRUE);
    MoveWindow(cbProcess_, lblW, y, Scale(320, dpi_), rowH, TRUE);
    y += rowH + gap;

    MoveWindow(lblMode_, 0, y, lblW, rowH, TRUE);
    MoveWindow(cbMode_, lblW, y, Scale(200, dpi_), rowH, TRUE);
    y += rowH + gap;

    if (audioOpts_.IsVisible()) {
        audioOpts_.Layout(0, y, w, dpi_);
        y += audioOpts_.PreferredHeight(dpi_) + gap;
    }

    int x = 0;
    int bw1 = MeasureButtonWidth(btnDownload_, dpi_, 96);
    int bw2 = MeasureButtonWidth(btnBatch_, dpi_, 115);
    int bw3 = MeasureButtonWidth(btnCollection_, dpi_, 120);
    MoveWindow(btnDownload_, x, y, bw1, Scale(30, dpi_), TRUE); x += bw1 + gap;
    MoveWindow(btnBatch_, x, y, bw2, Scale(30, dpi_), TRUE); x += bw2 + gap;
    MoveWindow(btnCollection_, x, y, bw3, Scale(30, dpi_), TRUE);
}

void ParseTab::ParseInput(const std::string& input) {
    SetTextUtf8(editInput_, input);
    ShowBatchMode(false);
    StartParse(input);
}

void ParseTab::ReparseCurrent() {
    if (!lastInput_.empty() && currentVideo_) {
        int curPage = static_cast<int>(SendMessageW(cbPages_, CB_GETCURSEL, 0, 0));
        StartParse(lastInput_, curPage);
    }
}

void ParseTab::StartParse(const std::string& rawInput, int preferredPage) {
    std::string input = Trim(rawInput);
    if (input.empty()) return;
    lastInput_ = input;
    int gen = ++parseGen_;
    if (ctx_.setMainStatus) ctx_.setMainStatus("正在解析视频信息…");
    EnableWindow(btnParse_, FALSE);

    std::thread([this, input, preferredPage, gen] {
        try {
            std::string resolved = ctx_.api.ResolveVideoLink(input);
            int64_t colMid = 0, colId = 0;
            if (BiliApi::TryParseCollectionLink(resolved, colMid, colId)) {
                auto items = ctx_.api.GetCollection(colMid, colId, [this, gen](int count) {
                    if (parseGen_.load() != gen) return;
                    PostUiTask(hwnd_, [this, count] {
                        if (ctx_.setMainStatus) ctx_.setMainStatus("已读取 " + std::to_string(count) + " 个合集视频…");
                    });
                });
                PostUiTask(hwnd_, [this, items = std::move(items), gen]() mutable {
                    EnableWindow(btnParse_, TRUE);
                    if (parseGen_.load() != gen) return;
                    std::vector<BatchJobItem> jobs;
                    std::string colTitle = "合集";
                    for (const auto& item : items) {
                        if (item.collectionTitle) colTitle = *item.collectionTitle;
                        BatchJobItem j;
                        j.bvid = item.bvid;
                        j.label = item.title;
                        j.collectionTitle = item.collectionTitle;
                        j.collectionNumber = item.collectionNumber;
                        jobs.push_back(std::move(j));
                    }
                    batchView_->SetJobs(std::move(jobs));
                    ShowBatchMode(true, colTitle);
                    if (ctx_.setMainStatus) ctx_.setMainStatus("合集共 " + std::to_string(items.size()) + " 个视频");
                });
                return;
            }

            std::string kind; int64_t id = 0;
            VideoInfo info;
            if (BiliApi::TryParseCourse(resolved, kind, id)) info = ctx_.api.GetCourse(resolved);
            else if (BiliApi::TryParsePgc(resolved, kind, id)) info = ctx_.api.GetPgc(resolved);
            else info = ctx_.api.GetVideo(resolved);

            int pageIdx = preferredPage >= 0 && preferredPage < static_cast<int>(info.pages.size())
                ? preferredPage
                : BiliApi::RequestedPage(resolved, static_cast<int>(info.pages.size()));

            int64_t session = ctx_.api.SessionVersion();
            PostUiTask(hwnd_, [this, info = std::move(info), pageIdx, session, gen]() mutable {
                EnableWindow(btnParse_, TRUE);
                if (parseGen_.load() != gen) return;
                currentVideo_ = std::move(info);
                parsedSessionVersion_ = session;
                SetTextUtf8(lblTitle_, currentVideo_->title + (currentVideo_->owner.empty() ? "" : "  ·  " + currentVideo_->owner));
                SendMessageW(cbPages_, CB_RESETCONTENT, 0, 0);
                for (const auto& p : currentVideo_->pages) {
                    auto w = ToWide(p.label);
                    SendMessageW(cbPages_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
                }
                SendMessageW(cbPages_, CB_SETCURSEL, pageIdx, 0);
                EnableWindow(btnBatch_, currentVideo_->pages.size() > 1 ? TRUE : FALSE);
                EnableWindow(btnCollection_, (currentVideo_->ownerId && currentVideo_->collectionId) ? TRUE : FALSE);
                ShowResults(true);
                LoadStreamsForPage(pageIdx);
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err, gen] {
                EnableWindow(btnParse_, TRUE);
                if (parseGen_.load() != gen) return;
                if (ctx_.setMainStatus) ctx_.setMainStatus("解析失败：" + err);
            });
        }
    }).detach();
}

void ParseTab::LoadStreamsForPage(int pageIndex) {
    if (!currentVideo_ || pageIndex < 0 || pageIndex >= static_cast<int>(currentVideo_->pages.size())) return;
    int gen = ++parseGen_;
    auto video = *currentVideo_;
    auto page = video.pages[pageIndex];
    if (ctx_.setMainStatus) ctx_.setMainStatus("正在获取画质列表…");
    EnableWindow(btnDownload_, FALSE);

    std::thread([this, video, page, gen] {
        try {
            auto streams = ctx_.api.GetStreamsForPage(video.bvid, page);
            int64_t session = ctx_.api.SessionVersion();
            PostUiTask(hwnd_, [this, streams = std::move(streams), session, gen]() mutable {
                if (parseGen_.load() != gen) return;
                currentStreams_ = std::move(streams);
                parsedSessionVersion_ = session;
                PopulateQualityCombos();
                ProbeSelectedSize();
                UpdateDownloadButtons();
                if (ctx_.setMainStatus) {
                    ctx_.setMainStatus(currentStreams_.isPreview
                        ? "当前账号仅能获取试看预览。"
                        : "解析完成");
                }
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err, gen] {
                if (parseGen_.load() != gen) return;
                currentStreams_ = {};
                PopulateQualityCombos();
                UpdateDownloadButtons();
                if (ctx_.setMainStatus) ctx_.setMainStatus("获取画质失败：" + err);
            });
        }
    }).detach();
}

void ParseTab::PopulateQualityCombos() {
    uniqueQualities_.clear();
    SendMessageW(cbQualities_, CB_RESETCONTENT, 0, 0);
    std::set<int> seen;
    for (const auto& v : currentStreams_.video) {
        if (seen.insert(v.quality).second) {
            uniqueQualities_.push_back(v.quality);
            auto w = ToWide(StreamLabels::Video(v.quality));
            SendMessageW(cbQualities_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
        }
    }
    if (!uniqueQualities_.empty()) SendMessageW(cbQualities_, CB_SETCURSEL, 0, 0);
    PopulateCodecComboForSelectedQuality();

    SendMessageW(cbAudios_, CB_RESETCONTENT, 0, 0);
    for (const auto& a : currentStreams_.audio) {
        auto w = ToWide(a.Label());
        SendMessageW(cbAudios_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    if (!currentStreams_.audio.empty()) SendMessageW(cbAudios_, CB_SETCURSEL, 0, 0);
}

void ParseTab::PopulateCodecComboForSelectedQuality() {
    filteredVideos_.clear();
    SendMessageW(cbCodecs_, CB_RESETCONTENT, 0, 0);
    int qIdx = static_cast<int>(SendMessageW(cbQualities_, CB_GETCURSEL, 0, 0));
    if (qIdx >= 0 && qIdx < static_cast<int>(uniqueQualities_.size())) {
        int qn = uniqueQualities_[qIdx];
        for (const auto& v : currentStreams_.video) {
            if (v.quality == qn) {
                filteredVideos_.push_back(v);
                std::string label = v.codec + " · " + std::to_string(v.bandwidth / 1000) + " kbps";
                auto w = ToWide(label);
                SendMessageW(cbCodecs_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
            }
        }
        if (!filteredVideos_.empty()) SendMessageW(cbCodecs_, CB_SETCURSEL, 0, 0);
    }
}

std::optional<VideoStream> ParseTab::SelectedVideoStream() const {
    int idx = static_cast<int>(SendMessageW(cbCodecs_, CB_GETCURSEL, 0, 0));
    if (idx >= 0 && idx < static_cast<int>(filteredVideos_.size())) return filteredVideos_[idx];
    return std::nullopt;
}

std::optional<AudioStream> ParseTab::SelectedAudioStream() const {
    int idx = static_cast<int>(SendMessageW(cbAudios_, CB_GETCURSEL, 0, 0));
    if (idx >= 0 && idx < static_cast<int>(currentStreams_.audio.size())) return currentStreams_.audio[idx];
    return std::nullopt;
}

void ParseTab::UpdateDownloadButtons() {
    int mode = static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0));
    bool canDl = false;
    if (currentVideo_) {
        if (mode == 3) canDl = !Trim(currentVideo_->coverUrl).empty();
        else if (mode == 2) canDl = SelectedAudioStream().has_value();
        else if (mode == 1) canDl = SelectedVideoStream().has_value();
        else canDl = SelectedVideoStream().has_value();
    }
    EnableWindow(btnDownload_, canDl ? TRUE : FALSE);
}

void ParseTab::ProbeSelectedSize() {
    if (sizeCancel_) sizeCancel_->store(true);
    sizeCancel_ = std::make_shared<std::atomic<bool>>(false);
    int gen = ++sizeGen_;
    auto cancel = sizeCancel_;

    int mode = static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0));
    if (mode == 3) {
        SetTextUtf8(lblSize_, "");
        return;
    }
    auto v = (mode == 0 || mode == 1) ? SelectedVideoStream() : std::nullopt;
    auto a = (mode == 0 || mode == 2) ? SelectedAudioStream() : std::nullopt;
    if (!v && !a) { SetTextUtf8(lblSize_, ""); return; }

    SetTextUtf8(lblSize_, Localizer::Dynamic("所选流大小: …"));
    std::thread([this, v, a, gen, cancel] {
        int64_t total = 0;
        bool known = true;
        if (v) {
            auto sz = ctx_.api.ProbeMediaSize(v->AllUrls(), cancel.get());
            if (sz) total += *sz; else known = false;
        }
        if (a && known) {
            auto sz = ctx_.api.ProbeMediaSize(a->AllUrls(), cancel.get());
            if (sz) total += *sz; else known = false;
        }
        if (cancel->load() || sizeGen_.load() != gen) return;
        std::string txt;
        if (known && total > 0) {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), "%.2f MiB", static_cast<double>(total) / 1048576.0);
            txt = std::string("所选流大小: ") + buf;
        } else {
            txt = "所选流大小: 未知";
        }
        PostUiTask(hwnd_, [this, txt, gen] {
            if (sizeGen_.load() != gen) return;
            SetTextUtf8(lblSize_, Localizer::Dynamic(txt));
        });
    }).detach();
}

void ParseTab::StartSingleDownload() {
    if (!currentVideo_) return;
    int pageIdx = std::max(0, static_cast<int>(SendMessageW(cbPages_, CB_GETCURSEL, 0, 0)));
    if (pageIdx >= static_cast<int>(currentVideo_->pages.size())) return;
    const auto& video = *currentVideo_;
    const auto& page = video.pages[pageIdx];
    int mode = std::max(0, static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0)));
    int procIdx = std::max(0, static_cast<int>(SendMessageW(cbProcess_, CB_GETCURSEL, 0, 0)));
    VideoProcessing proc = static_cast<VideoProcessing>(procIdx);

    auto selV = (mode == 0 || mode == 1) ? SelectedVideoStream() : std::nullopt;
    auto selA = (mode == 0 || mode == 2) ? SelectedAudioStream() : std::nullopt;

    std::string ext = ".mp4";
    if (mode == 3) {
        ext = ".jpg";
    } else if (mode == 2) {
        ext = (selA && BatchPolicy::NeedsMatroska(*selA)) ? ".mkv" : ".m4a";
    } else if (selA && BatchPolicy::NeedsMatroska(*selA)) {
        ext = ".mkv";
    }

    std::string baseName = (mode == 2)
        ? DownloadNaming::AudioBaseName(video, &page)
        : DownloadNaming::BaseName(video, &page, pageIdx + 1, selV ? &*selV : nullptr, selA ? &*selA : nullptr);

    std::filesystem::path targetDir = DownloadNaming::Folder(PathFromUtf8(ctx_.settings.downloadDirectory), video);
    std::filesystem::path dest;

    if (ctx_.settings.useDefaultVideoDirectory) {
        std::filesystem::create_directories(targetDir);
        dest = targetDir / PathFromUtf8(baseName + ext);
        for (int n = 1; std::filesystem::exists(dest); ++n) {
            dest = targetDir / PathFromUtf8(baseName + " (" + std::to_string(n) + ")" + ext);
        }
    } else {
        std::vector<std::pair<std::string, std::string>> filters;
        if (mode == 3) filters = {{"Image", "*.jpg;*.png;*.webp"}};
        else if (mode == 2) filters = {{"M4A", "*.m4a"}, {"MKV", "*.mkv"}};
        else filters = {{"MP4", "*.mp4"}, {"MKV", "*.mkv"}};
        auto picked = PickSaveFileDialog(GetAncestor(hwnd_, GA_ROOT), Localizer::Translate("保存文件"),
                                         ctx_.settings.downloadDirectory, baseName + ext, filters, ext.substr(1));
        if (!picked) return;
        dest = PathFromUtf8(*picked);
    }

    std::optional<AudioMetadata> audioMeta;
    if (mode == 2) {
        try {
            audioMeta = audioOpts_.ReadOptions().ForVideo(video, &page);
        } catch (const std::exception& ex) {
            ShowInfoDialog(GetAncestor(hwnd_, GA_ROOT), "BiliDesktop", Localizer::Dynamic(ex.what()), true);
            return;
        }
    }

    std::string ua = ctx_.api.UserAgent();
    int64_t session = parsedSessionVersion_;
    bool allowPreview = currentStreams_.isPreview;
    std::string taskTitle = video.pages.size() > 1 ? (video.title + " · " + page.label) : video.title;

    if (mode == 3) {
        std::string cover = StartsWith(video.coverUrl, "//") ? ("https:" + video.coverUrl) : video.coverUrl;
        if (StartsWith(cover, "http://")) cover = "https://" + cover.substr(7);
        ctx_.queue.Enqueue(taskTitle, PathToUtf8(dest), [cover, dest, ua](TransferControl& ctrl, const std::function<void(const std::string&)>& report) {
            MediaDownload::Download(std::nullopt, std::nullopt, cover, dest, ua, report, VideoProcessing::Copy, &ctrl);
            return PathToUtf8(dest);
        });
    } else {
        ctx_.queue.Enqueue(taskTitle, PathToUtf8(dest), [this, video, page, selV, selA, allowPreview, session, dest, ua, proc, audioMeta](TransferControl& ctrl, const std::function<void(const std::string&)>& report) {
            MediaDownload::DownloadFresh(ctx_.api, video.bvid, page, selV, selA, allowPreview, session, dest, ua, report, proc, &ctrl, audioMeta);
            return PathToUtf8(dest);
        });
    }

    if (ctx_.openDownloadQueue) ctx_.openDownloadQueue();
}

void ParseTab::OpenBatchParts() {
    if (!currentVideo_) return;
    std::vector<BatchJobItem> jobs;
    for (size_t i = 0; i < currentVideo_->pages.size(); ++i) {
        BatchJobItem j;
        j.bvid = currentVideo_->bvid;
        j.label = currentVideo_->pages[i].label;
        j.video = *currentVideo_;
        j.page = currentVideo_->pages[i];
        j.pageNumber = static_cast<int>(i) + 1;
        jobs.push_back(std::move(j));
    }
    batchView_->SetJobs(std::move(jobs));
    ShowBatchMode(true, currentVideo_->title);
}

void ParseTab::OpenCollectionBatch() {
    if (!currentVideo_ || !currentVideo_->ownerId || !currentVideo_->collectionId) return;
    int64_t mid = *currentVideo_->ownerId;
    int64_t sid = *currentVideo_->collectionId;
    std::string fallbackTitle = currentVideo_->collectionTitle.value_or(currentVideo_->title);
    if (ctx_.setMainStatus) ctx_.setMainStatus("正在读取合集…");

    std::thread([this, mid, sid, fallbackTitle] {
        try {
            auto items = ctx_.api.GetCollection(mid, sid, [this](int count) {
                PostUiTask(hwnd_, [this, count] {
                    if (ctx_.setMainStatus) ctx_.setMainStatus("已读取 " + std::to_string(count) + " 个合集视频…");
                });
            });
            PostUiTask(hwnd_, [this, items = std::move(items), fallbackTitle]() mutable {
                std::vector<BatchJobItem> jobs;
                std::string colTitle = fallbackTitle;
                for (const auto& item : items) {
                    if (item.collectionTitle) colTitle = *item.collectionTitle;
                    BatchJobItem j;
                    j.bvid = item.bvid;
                    j.label = item.title;
                    j.collectionTitle = item.collectionTitle;
                    j.collectionNumber = item.collectionNumber;
                    jobs.push_back(std::move(j));
                }
                batchView_->SetJobs(std::move(jobs));
                ShowBatchMode(true, colTitle);
                if (ctx_.setMainStatus) ctx_.setMainStatus("合集共 " + std::to_string(items.size()) + " 个视频");
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err] {
                if (ctx_.setMainStatus) ctx_.setMainStatus("读取合集失败：" + err);
            });
        }
    }).detach();
}

} // namespace bili::ui
