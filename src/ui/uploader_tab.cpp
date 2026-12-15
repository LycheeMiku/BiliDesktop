#include "ui/uploader_tab.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"

#include <thread>

namespace bili::ui {

namespace {
constexpr const wchar_t* kUploaderTabClass = L"BiliDesktopUploaderTab";
enum { IDC_INPUT = 2201, IDC_FETCH, IDC_CANCEL };
}

UploaderTab::UploaderTab(AppContext& ctx) : ctx_(ctx) {}

UploaderTab::~UploaderTab() {
    if (cancelFlag_) cancelFlag_->store(true);
}

HWND UploaderTab::Create(HWND parent) {
    RegisterClassOnce(ctx_.hInstance, kUploaderTabClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    hwnd_ = CreateWindowExW(0, kUploaderTabClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 700, 460, parent, nullptr, ctx_.hInstance, this);
    return hwnd_;
}

LRESULT CALLBACK UploaderTab::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    UploaderTab* self = reinterpret_cast<UploaderTab*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<UploaderTab*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT UploaderTab::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;
    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            fonts_.CreateForDpi(dpi_);
            lblInput_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 120, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            editInput_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 300, 26, hwnd_, reinterpret_cast<HMENU>(IDC_INPUT), ctx_.hInstance, nullptr);
            btnFetch_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 96, 26, hwnd_, reinterpret_cast<HMENU>(IDC_FETCH), ctx_.hInstance, nullptr);
            btnCancel_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, 0, 0, 86, 26, hwnd_, reinterpret_cast<HMENU>(IDC_CANCEL), ctx_.hInstance, nullptr);
            lblStatus_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 400, 22, hwnd_, nullptr, ctx_.hInstance, nullptr);
            EnableEnterSubmit(editInput_, [this] { StartFetch(); });

            batchView_ = std::make_unique<BatchView>(ctx_);
            batchView_->Create(hwnd_);
            ShowWindow(batchView_->Hwnd(), SW_SHOW);

            SetFontAllChildren(hwnd_, fonts_.regular);
            EnableTabPageTheme(hwnd_);
            RefreshLabels();
            return 0;
        }
        case WM_SIZE:
            Layout();
            return 0;
        case WM_ERASEBKGND:
            return PaintTabPageBackground(hwnd_, reinterpret_cast<HDC>(wParam)) ? 1 : 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            return HandleTabCtlColor(reinterpret_cast<HDC>(wParam));
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_FETCH && code == BN_CLICKED) StartFetch();
            else if (id == IDC_CANCEL && code == BN_CLICKED) CancelFetch();
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void UploaderTab::UpdateFont(const UiFonts& fonts) {
    dpi_ = fonts.dpi;
    fonts_.CreateForDpi(dpi_);
    SetFontAllChildren(hwnd_, fonts_.regular);
    if (batchView_) batchView_->UpdateFont(fonts_);
    Layout();
}

void UploaderTab::RefreshLabels() {
    SetTextUtf8(lblInput_, Localizer::Translate("UP 主 UID 或主页链接"));
    SetEditCueBanner(editInput_, Localizer::Translate("UP 主 UID 或主页链接"));
    SetTextUtf8(btnFetch_, Localizer::Translate("查询投稿"));
    SetTextUtf8(btnCancel_, Localizer::Translate("取消"));
    if (batchView_) batchView_->RefreshLabels();
    Layout();
}

void UploaderTab::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int gap = Scale(8, dpi_);
    int rowH = Scale(26, dpi_);

    int lblW = std::max(Scale(120, dpi_), MeasureTextWidth(lblInput_, dpi_) + Scale(8, dpi_));
    int btnW = MeasureButtonWidth(btnFetch_, dpi_, 88);
    int canW = MeasureButtonWidth(btnCancel_, dpi_, 76);
    MoveWindow(lblInput_, 0, 0, lblW, rowH, TRUE);
    MoveWindow(editInput_, lblW + gap, 0, std::max(80, w - lblW - btnW - canW - gap * 3), rowH, TRUE);
    MoveWindow(btnFetch_, w - btnW - canW - gap, 0, btnW, rowH, TRUE);
    MoveWindow(btnCancel_, w - canW, 0, canW, rowH, TRUE);

    int y = rowH + gap;
    MoveWindow(lblStatus_, 0, y, w, Scale(22, dpi_), TRUE);
    y += Scale(26, dpi_);
    if (batchView_) MoveWindow(batchView_->Hwnd(), 0, y, w, std::max(100, h - y), TRUE);
}

void UploaderTab::QueryUploader(const std::string& input) {
    SetTextUtf8(editInput_, input);
    StartFetch();
}

void UploaderTab::StartFetch() {
    int64_t mid = 0;
    if (!BiliApi::TryParseUploader(GetTextUtf8(editInput_), mid)) {
        SetTextUtf8(lblStatus_, Localizer::Translate("请输入有效的 UP 主 UID 或空间链接。"));
        return;
    }
    if (cancelFlag_) cancelFlag_->store(true);
    cancelFlag_ = std::make_shared<std::atomic<bool>>(false);
    int gen = ++gen_;
    auto cancel = cancelFlag_;

    EnableWindow(btnFetch_, FALSE);
    EnableWindow(btnCancel_, TRUE);
    SetTextUtf8(lblStatus_, Localizer::Translate("正在查询 UP 主投稿…"));

    std::thread([this, mid, gen, cancel] {
        try {
            auto videos = ctx_.api.GetUploaderVideos(mid, [this, gen](int count) {
                if (gen_.load() != gen) return;
                PostUiTask(hwnd_, [this, count] {
                    SetTextUtf8(lblStatus_, Localizer::Dynamic("已读取 " + std::to_string(count) + " 个视频…"));
                });
            }, cancel.get());

            PostUiTask(hwnd_, [this, videos = std::move(videos), gen]() mutable {
                EnableWindow(btnFetch_, TRUE);
                EnableWindow(btnCancel_, FALSE);
                if (gen_.load() != gen) return;
                std::vector<BatchJobItem> jobs;
                jobs.reserve(videos.size());
                for (const auto& v : videos) {
                    BatchJobItem j;
                    j.bvid = v.bvid;
                    j.label = v.title;
                    jobs.push_back(std::move(j));
                }
                batchView_->SetJobs(std::move(jobs));
                SetTextUtf8(lblStatus_, Localizer::Dynamic("共读取 " + std::to_string(videos.size()) + " 个视频"));
            });
        } catch (const std::exception& ex) {
            std::string err = ex.what();
            PostUiTask(hwnd_, [this, err, gen] {
                EnableWindow(btnFetch_, TRUE);
                EnableWindow(btnCancel_, FALSE);
                if (gen_.load() != gen) return;
                SetTextUtf8(lblStatus_, Localizer::Dynamic("查询失败：" + err));
            });
        }
    }).detach();
}

void UploaderTab::CancelFetch() {
    if (cancelFlag_) cancelFlag_->store(true);
    EnableWindow(btnCancel_, FALSE);
}

} // namespace bili::ui
