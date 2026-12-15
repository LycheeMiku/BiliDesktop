#include "ui/keyword_tab.hpp"
#include "core/localizer.hpp"
#include "core/utf8.hpp"
#include "ui/listview_helpers.hpp"

#include <cstdio>
#include <ctime>

namespace bili::ui {

namespace {
constexpr const wchar_t* kKwTabClass = L"BiliDesktopKeywordTab";
enum {
    IDC_KW = 2401,
    IDC_ADD_TERM,
    IDC_REM_TERM,
    IDC_TERMS,
    IDC_BROWSE,
    IDC_MODE,
    IDC_DATE,
    IDC_TIME,
    IDC_INTERVAL,
    IDC_RATE,
    IDC_ADD_RULE,
    IDC_RULES,
    IDC_RUN,
    IDC_TOGGLE,
    IDC_REMOVE,
};
constexpr int kIntervalSec[] = {30, 60, 120, 180, 300, 900, 3600, 21600, 43200, 86400};
constexpr const char* kIntervalLabels[] = {"30 秒", "1 分钟", "2 分钟", "3 分钟", "5 分钟", "15 分钟", "1 小时", "6 小时", "12 小时", "24 小时"};
} // namespace

KeywordTab::KeywordTab(AppContext& ctx) : ctx_(ctx) {}

HWND KeywordTab::Create(HWND parent) {
    RegisterClassOnce(ctx_.hInstance, kKwTabClass, WndProc, reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
    hwnd_ = CreateWindowExW(0, kKwTabClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 700, 460, parent, nullptr, ctx_.hInstance, this);
    return hwnd_;
}

LRESULT CALLBACK KeywordTab::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    KeywordTab* self = reinterpret_cast<KeywordTab*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<KeywordTab*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    return self ? self->HandleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT KeywordTab::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (HandleInvokeMessage(msg, wParam, lParam)) return 0;
    switch (msg) {
        case WM_CREATE: {
            dpi_ = GetWindowDpiSafe(hwnd_);
            fonts_.CreateForDpi(dpi_);

            lblHint_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 500, 20, hwnd_, nullptr, ctx_.hInstance, nullptr);
            editKeyword_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 300, 26, hwnd_, reinterpret_cast<HMENU>(IDC_KW), ctx_.hInstance, nullptr);
            btnAddTerm_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 88, 26, hwnd_, reinterpret_cast<HMENU>(IDC_ADD_TERM), ctx_.hInstance, nullptr);
            btnRemoveTerm_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 88, 26, hwnd_, reinterpret_cast<HMENU>(IDC_REM_TERM), ctx_.hInstance, nullptr);
            EnableEnterSubmit(editKeyword_, [this] { AddTerm(); });

            lblTerms_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 75, 22, hwnd_, nullptr, ctx_.hInstance, nullptr);
            lbTerms_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LBS_NOINTEGRALHEIGHT | LBS_MULTICOLUMN | WS_HSCROLL, 0, 0, 400, 44, hwnd_, reinterpret_cast<HMENU>(IDC_TERMS), ctx_.hInstance, nullptr);

            editDir_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_READONLY, 0, 0, 400, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            btnBrowse_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 90, 26, hwnd_, reinterpret_cast<HMENU>(IDC_BROWSE), ctx_.hInstance, nullptr);

            lblMode_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 62, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbMode_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 100, 140, hwnd_, reinterpret_cast<HMENU>(IDC_MODE), ctx_.hInstance, nullptr);
            lblSince_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 62, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            dtSinceDate_ = CreateWindowExW(0, DATETIMEPICK_CLASSW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | DTS_SHORTDATECENTURYFORMAT, 0, 0, 120, 26, hwnd_, reinterpret_cast<HMENU>(IDC_DATE), ctx_.hInstance, nullptr);
            editSinceTime_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"00:00", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 56, 26, hwnd_, reinterpret_cast<HMENU>(IDC_TIME), ctx_.hInstance, nullptr);
            lblInterval_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 50, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbInterval_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 92, 240, hwnd_, reinterpret_cast<HMENU>(IDC_INTERVAL), ctx_.hInstance, nullptr);
            lblRate_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 50, 26, hwnd_, nullptr, ctx_.hInstance, nullptr);
            cbRate_ = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 96, 140, hwnd_, reinterpret_cast<HMENU>(IDC_RATE), ctx_.hInstance, nullptr);
            btnAddRule_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 0, 92, 26, hwnd_, reinterpret_cast<HMENU>(IDC_ADD_RULE), ctx_.hInstance, nullptr);

            lvRules_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL, 0, 0, 600, 180, hwnd_, reinterpret_cast<HMENU>(IDC_RULES), ctx_.hInstance, nullptr);
            SetupReportListView(lvRules_, false, false);
            AddListViewColumn(lvRules_, 0, Localizer::Translate("关键词"), Scale(150, dpi_));
            AddListViewColumn(lvRules_, 1, Localizer::Translate("匹配方式"), Scale(76, dpi_));
            AddListViewColumn(lvRules_, 2, Localizer::Translate("起始时间"), Scale(120, dpi_));
            AddListViewColumn(lvRules_, 3, Localizer::Translate("目录"), Scale(140, dpi_));
            AddListViewColumn(lvRules_, 4, Localizer::Translate("间隔"), Scale(74, dpi_));
            AddListViewColumn(lvRules_, 5, Localizer::Translate("速率"), Scale(76, dpi_));
            AddListViewColumn(lvRules_, 6, Localizer::Translate("启用"), Scale(56, dpi_));
            AddListViewColumn(lvRules_, 7, Localizer::Translate("状态"), Scale(160, dpi_));

            btnRun_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 92, 26, hwnd_, reinterpret_cast<HMENU>(IDC_RUN), ctx_.hInstance, nullptr);
            btnToggle_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 92, 26, hwnd_, reinterpret_cast<HMENU>(IDC_TOGGLE), ctx_.hInstance, nullptr);
            btnRemove_ = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 92, 26, hwnd_, reinterpret_cast<HMENU>(IDC_REMOVE), ctx_.hInstance, nullptr);
            lblStatus_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 500, 22, hwnd_, nullptr, ctx_.hInstance, nullptr);

            SetFontAllChildren(hwnd_, fonts_.regular);
            for (HWND cb : {cbMode_, cbInterval_, cbRate_}) SetupComboDropHeight(cb);
            EnableTabPageTheme(hwnd_);
            SetTextUtf8(editDir_, ctx_.settings.downloadDirectory);
            RefreshLabels();
            SendMessageW(cbInterval_, CB_SETCURSEL, 5, 0); // 15 min default
            RefreshRules();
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
            if (id == IDC_ADD_TERM && code == BN_CLICKED) AddTerm();
            else if (id == IDC_REM_TERM && code == BN_CLICKED) RemoveTerm();
            else if (id == IDC_BROWSE && code == BN_CLICKED) {
                auto p = PickFolderDialog(GetAncestor(hwnd_, GA_ROOT), Localizer::Translate("选择目录"), GetTextUtf8(editDir_));
                if (p) SetTextUtf8(editDir_, *p);
            } else if (id == IDC_ADD_RULE && code == BN_CLICKED) AddRule();
            else if (id == IDC_RUN && code == BN_CLICKED) RunRule();
            else if (id == IDC_TOGGLE && code == BN_CLICKED) ToggleRule();
            else if (id == IDC_REMOVE && code == BN_CLICKED) RemoveRule();
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void KeywordTab::UpdateFont(const UiFonts& fonts) {
    dpi_ = fonts.dpi;
    fonts_.CreateForDpi(dpi_);
    SetFontAllChildren(hwnd_, fonts_.regular);
    Layout();
}

void KeywordTab::RefreshLabels() {
    SetTextUtf8(lblHint_, Localizer::Translate("逐个添加关键词（匹配视频标题、简介或标签）"));
    SetTextUtf8(btnAddTerm_, Localizer::Translate("添加关键词"));
    SetTextUtf8(btnRemoveTerm_, Localizer::Translate("移除选中"));
    SetTextUtf8(lblTerms_, Localizer::Translate("已添加"));
    SetTextUtf8(btnBrowse_, Localizer::Translate("选择目录"));
    SetTextUtf8(lblMode_, Localizer::Translate("匹配方式"));
    SetTextUtf8(lblSince_, Localizer::Translate("起始时间"));
    SetTextUtf8(lblInterval_, Localizer::Translate("间隔"));
    SetTextUtf8(lblRate_, Localizer::Translate("速率"));
    SetTextUtf8(btnAddRule_, Localizer::Translate("添加规则"));
    SetTextUtf8(btnRun_, Localizer::Translate("立即检查"));
    SetTextUtf8(btnToggle_, Localizer::Translate("暂停 / 启用"));
    SetTextUtf8(btnRemove_, Localizer::Translate("删除规则"));

    int mSel = std::max(0, static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbMode_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"满足任意", "必须全部"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbMode_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbMode_, CB_SETCURSEL, mSel, 0);

    int iSel = std::max(0, static_cast<int>(SendMessageW(cbInterval_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbInterval_, CB_RESETCONTENT, 0, 0);
    for (const char* s : kIntervalLabels) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbInterval_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbInterval_, CB_SETCURSEL, iSel, 0);

    int rSel = std::max(0, static_cast<int>(SendMessageW(cbRate_, CB_GETCURSEL, 0, 0)));
    SendMessageW(cbRate_, CB_RESETCONTENT, 0, 0);
    for (const char* s : {"软件默认", "更低"}) {
        auto w = Localizer::TranslateW(s);
        SendMessageW(cbRate_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    }
    SendMessageW(cbRate_, CB_SETCURSEL, rSel, 0);

    SetListViewColumnText(lvRules_, 0, Localizer::Translate("关键词"));
    SetListViewColumnText(lvRules_, 1, Localizer::Translate("匹配方式"));
    SetListViewColumnText(lvRules_, 2, Localizer::Translate("起始时间"));
    SetListViewColumnText(lvRules_, 3, Localizer::Translate("目录"));
    SetListViewColumnText(lvRules_, 4, Localizer::Translate("间隔"));
    SetListViewColumnText(lvRules_, 5, Localizer::Translate("速率"));
    SetListViewColumnText(lvRules_, 6, Localizer::Translate("启用"));
    SetListViewColumnText(lvRules_, 7, Localizer::Translate("状态"));
    Layout();
    RefreshRules();
}

void KeywordTab::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int gap = Scale(6, dpi_);
    int rowH = Scale(26, dpi_);
    int y = 0;

    MoveWindow(lblHint_, 0, y, w, Scale(18, dpi_), TRUE);
    y += Scale(20, dpi_);

    int addTermW = MeasureButtonWidth(btnAddTerm_, dpi_, 86);
    int remTermW = MeasureButtonWidth(btnRemoveTerm_, dpi_, 86);
    MoveWindow(editKeyword_, 0, y, std::max(80, w - addTermW - remTermW - gap * 2), rowH, TRUE);
    MoveWindow(btnAddTerm_, w - addTermW - remTermW - gap, y, addTermW, rowH, TRUE);
    MoveWindow(btnRemoveTerm_, w - remTermW, y, remTermW, rowH, TRUE);
    y += rowH + gap;

    int tlW = std::max(Scale(54, dpi_), MeasureTextWidth(lblTerms_, dpi_) + Scale(8, dpi_));
    int lbH = Scale(46, dpi_);
    MoveWindow(lblTerms_, 0, y + Scale(4, dpi_), tlW, Scale(20, dpi_), TRUE);
    MoveWindow(lbTerms_, tlW + gap, y, std::max(100, w - tlW - gap), lbH, TRUE);
    SendMessageW(lbTerms_, LB_SETCOLUMNWIDTH, Scale(120, dpi_), 0);
    y += lbH + gap;

    int browseW = MeasureButtonWidth(btnBrowse_, dpi_, 88);
    MoveWindow(editDir_, 0, y, std::max(100, w - browseW - gap), rowH, TRUE);
    MoveWindow(btnBrowse_, w - browseW, y, browseW, rowH, TRUE);
    y += rowH + gap;

    // Flow-wrap row for rule options (Mode, Since, Interval, Rate, Add Rule)
    int x = 0;
    auto placePair = [&](HWND lbl, HWND ctrl1, int w1, HWND ctrl2, int w2) {
        int lw = lbl ? (MeasureTextWidth(lbl, dpi_) + Scale(6, dpi_)) : 0;
        int total = lw + w1 + (ctrl2 ? (Scale(4, dpi_) + w2) : 0);
        if (x > 0 && x + total > w) {
            x = 0;
            y += rowH + Scale(6, dpi_);
        }
        if (lbl) { MoveWindow(lbl, x, y, lw, rowH, TRUE); x += lw + Scale(2, dpi_); }
        MoveWindow(ctrl1, x, y, w1, rowH, TRUE); x += w1;
        if (ctrl2) { x += Scale(4, dpi_); MoveWindow(ctrl2, x, y, w2, rowH, TRUE); x += w2; }
        x += Scale(10, dpi_);
    };
    placePair(lblMode_, cbMode_, Scale(104, dpi_), nullptr, 0);
    placePair(lblSince_, dtSinceDate_, Scale(116, dpi_), editSinceTime_, Scale(54, dpi_));
    placePair(lblInterval_, cbInterval_, Scale(98, dpi_), nullptr, 0);
    placePair(lblRate_, cbRate_, Scale(100, dpi_), nullptr, 0);
    int addRuleW = MeasureButtonWidth(btnAddRule_, dpi_, 86);
    if (x > 0 && x + addRuleW > w) { x = 0; y += rowH + Scale(6, dpi_); }
    MoveWindow(btnAddRule_, x, y, addRuleW, rowH, TRUE);
    y += rowH + Scale(8, dpi_);

    int bottomH = rowH + gap + Scale(22, dpi_);
    int lvH = std::max(Scale(90, dpi_), h - y - bottomH - gap);
    MoveWindow(lvRules_, 0, y, w, lvH, TRUE);
    y += lvH + gap;

    int ax = 0;
    int runW = MeasureButtonWidth(btnRun_, dpi_, 86);
    int togW = MeasureButtonWidth(btnToggle_, dpi_, 96);
    int remW = MeasureButtonWidth(btnRemove_, dpi_, 86);
    MoveWindow(btnRun_, ax, y, runW, rowH, TRUE); ax += runW + gap;
    MoveWindow(btnToggle_, ax, y, togW, rowH, TRUE); ax += togW + gap;
    MoveWindow(btnRemove_, ax, y, remW, rowH, TRUE);
    y += rowH + Scale(4, dpi_);

    MoveWindow(lblStatus_, 0, y, w, Scale(22, dpi_), TRUE);
}

void KeywordTab::AddTerm() {
    std::string term = Trim(GetTextUtf8(editKeyword_));
    if (term.empty()) return;
    for (const auto& t : pendingTerms_) {
        if (EqualsIgnoreCaseAscii(t, term)) { SetTextUtf8(editKeyword_, ""); return; }
    }
    pendingTerms_.push_back(term);
    auto w = ToWide(term);
    SendMessageW(lbTerms_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
    SetTextUtf8(editKeyword_, "");
}

void KeywordTab::RemoveTerm() {
    int sel = static_cast<int>(SendMessageW(lbTerms_, LB_GETCURSEL, 0, 0));
    if (sel < 0 || sel >= static_cast<int>(pendingTerms_.size())) return;
    pendingTerms_.erase(pendingTerms_.begin() + sel);
    SendMessageW(lbTerms_, LB_DELETESTRING, sel, 0);
}

void KeywordTab::AddRule() {
    if (!ctx_.backupStore) return;
    std::string typed = Trim(GetTextUtf8(editKeyword_));
    if (!typed.empty()) AddTerm();
    if (pendingTerms_.empty()) {
        SetTextUtf8(lblStatus_, Localizer::Translate("请先添加至少一个关键词。"));
        return;
    }

    SYSTEMTIME st{};
    DateTime_GetSystemtime(dtSinceDate_, &st);
    int hh = 0, mm = 0;
    std::string timeStr = Trim(GetTextUtf8(editSinceTime_));
    if (std::sscanf(timeStr.c_str(), "%d:%d", &hh, &mm) != 2 || hh < 0 || hh > 23 || mm < 0 || mm > 59) {
        SetTextUtf8(lblStatus_, Localizer::Translate("起始时间格式无效（HH:mm）。"));
        return;
    }
    std::tm tmLocal{};
    tmLocal.tm_year = st.wYear - 1900;
    tmLocal.tm_mon = st.wMonth - 1;
    tmLocal.tm_mday = st.wDay;
    tmLocal.tm_hour = hh;
    tmLocal.tm_min = mm;
    tmLocal.tm_sec = 0;
    tmLocal.tm_isdst = -1;
    std::time_t sinceUnix = std::mktime(&tmLocal);

    int modeIdx = std::max(0, static_cast<int>(SendMessageW(cbMode_, CB_GETCURSEL, 0, 0)));
    int intIdx = std::clamp(static_cast<int>(SendMessageW(cbInterval_, CB_GETCURSEL, 0, 0)), 0, 9);
    int rateIdx = std::max(0, static_cast<int>(SendMessageW(cbRate_, CB_GETCURSEL, 0, 0)));
    int queryDelay = (rateIdx == 1) ? 1500 : 250;

    try {
        ctx_.backupStore->AddKeyword(pendingTerms_, static_cast<int64_t>(sinceUnix), GetTextUtf8(editDir_),
                                     kIntervalSec[intIdx], modeIdx == 1 ? KeywordMatchMode::All : KeywordMatchMode::Any, queryDelay);
        pendingTerms_.clear();
        SendMessageW(lbTerms_, LB_RESETCONTENT, 0, 0);
        RefreshRules();
        if (ctx_.keywordEngine) ctx_.keywordEngine->TriggerCheckNow();
        SetTextUtf8(lblStatus_, Localizer::Translate("关键词规则已添加"));
    } catch (const std::exception& ex) {
        SetTextUtf8(lblStatus_, Localizer::Dynamic(std::string("添加失败：") + ex.what()));
    }
}

void KeywordTab::RefreshRules() {
    if (!ctx_.backupStore || !lvRules_) return;
    int selIdx = GetSelectedIndex(lvRules_);
    int64_t selId = (selIdx >= 0 && selIdx < static_cast<int>(rules_.size())) ? rules_[selIdx].id : -1;
    try { rules_ = ctx_.backupStore->ListKeywords(); } catch (...) { return; }

    ListView_DeleteAllItems(lvRules_);
    for (size_t i = 0; i < rules_.size(); ++i) {
        const auto& r = rules_[i];
        int row = InsertListViewRow(lvRules_, static_cast<int>(i), {
            r.KeywordsDisplay(),
            Localizer::Dynamic(r.ModeDisplay()),
            r.SinceDisplay(),
            r.directory,
            r.IntervalDisplay(),
            Localizer::Dynamic(r.RateDisplay()),
            Localizer::Translate(r.enabled ? "已启用" : "已暂停"),
            Localizer::Dynamic(r.status)
        }, static_cast<LPARAM>(r.id));
        if (row >= 0 && r.id == selId) {
            ListView_SetItemState(lvRules_, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        }
    }
}

void KeywordTab::RunRule() {
    int sel = GetSelectedIndex(lvRules_);
    if (sel < 0 || sel >= static_cast<int>(rules_.size())) return;
    ctx_.backupStore->RunKeywordNow(rules_[sel].id);
    if (ctx_.keywordEngine) ctx_.keywordEngine->TriggerCheckNow();
    RefreshRules();
}

void KeywordTab::ToggleRule() {
    int sel = GetSelectedIndex(lvRules_);
    if (sel < 0 || sel >= static_cast<int>(rules_.size())) return;
    ctx_.backupStore->SetKeywordEnabled(rules_[sel].id, !rules_[sel].enabled);
    if (ctx_.keywordEngine) ctx_.keywordEngine->TriggerCheckNow();
    RefreshRules();
}

void KeywordTab::RemoveRule() {
    int sel = GetSelectedIndex(lvRules_);
    if (sel < 0 || sel >= static_cast<int>(rules_.size())) return;
    ctx_.backupStore->RemoveKeyword(rules_[sel].id);
    RefreshRules();
}

} // namespace bili::ui
