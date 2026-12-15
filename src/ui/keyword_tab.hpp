#pragma once

#include "core/backup_store.hpp"
#include "ui/app_context.hpp"
#include "ui/dpi_theme.hpp"
#include <windows.h>
#include <string>
#include <vector>

namespace bili::ui {

class KeywordTab {
public:
    explicit KeywordTab(AppContext& ctx);
    ~KeywordTab() = default;

    HWND Create(HWND parent);
    HWND Hwnd() const { return hwnd_; }
    void RefreshRules();
    void RefreshLabels();
    void UpdateFont(const UiFonts& fonts);

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void Layout();
    void AddTerm();
    void RemoveTerm();
    void AddRule();
    void RunRule();
    void ToggleRule();
    void RemoveRule();

    AppContext& ctx_;
    HWND hwnd_ = nullptr;
    UiFonts fonts_;
    UINT dpi_ = 96;

    HWND lblHint_ = nullptr;
    HWND editKeyword_ = nullptr;
    HWND btnAddTerm_ = nullptr;
    HWND btnRemoveTerm_ = nullptr;
    HWND lblTerms_ = nullptr;
    HWND lbTerms_ = nullptr;
    HWND editDir_ = nullptr;
    HWND btnBrowse_ = nullptr;

    HWND lblMode_ = nullptr;
    HWND cbMode_ = nullptr;
    HWND lblSince_ = nullptr;
    HWND dtSinceDate_ = nullptr;
    HWND editSinceTime_ = nullptr;
    HWND lblInterval_ = nullptr;
    HWND cbInterval_ = nullptr;
    HWND lblRate_ = nullptr;
    HWND cbRate_ = nullptr;
    HWND btnAddRule_ = nullptr;

    HWND lvRules_ = nullptr;
    HWND btnRun_ = nullptr;
    HWND btnToggle_ = nullptr;
    HWND btnRemove_ = nullptr;
    HWND lblStatus_ = nullptr;

    std::vector<std::string> pendingTerms_;
    std::vector<KeywordRule> rules_;
};

} // namespace bili::ui
