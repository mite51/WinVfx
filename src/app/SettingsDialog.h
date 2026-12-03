#pragma once

#include "common/Types.h"

#include <windows.h>
#include <functional>
#include <vector>

namespace winvfx {

struct SettingsCallbacks {
    std::function<void()> onConfigChanged;
    std::function<void()> onReloadShaders;
    std::function<void()> onRestoreAll;
};

class SettingsDialog {
public:
    SettingsDialog(AppConfig& config, SettingsCallbacks callbacks);
    ~SettingsDialog();

    void Show(HICON appIcon = nullptr);
    void Close();
    void RefreshFromConfig();
    HWND Hwnd() const { return hwnd_; }
    bool IsVisible() const { return hwnd_ != nullptr && IsWindowVisible(hwnd_) != FALSE; }

private:
    enum class Page : int {
        AllSettings = 0,
        MacGenie = 1,
        TileEffect = 2,
        Blinds = 3,
        ClothSim = 4,
        PortalWormhole = 5,
        FireBurn = 6,
        ElasticMorph = 7,
        Count = 8
    };

    struct SliderBinding {
        HWND slider = nullptr;
        HWND valueLabel = nullptr;
        int controlId = 0;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK RightPanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK NavListSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                                UINT_PTR subId, DWORD_PTR refData);
    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleRightPanelMessage(HWND panel, UINT msg, WPARAM wp, LPARAM lp);

    void CreateFontsAndBrushes();
    void DestroyFontsAndBrushes();
    void PopulateNavList();
    void SelectPage(Page page);
    void ClearRightPanel();
    void BuildRightPanel(Page page);
    void UpdateRightScrollBar();
    void ScrollRightPanelTo(int newScrollY);
    void HandleCommand(int id, int notifyCode, HWND ctrl);
    void HandleSliderChanged(HWND slider, UINT scrollCode);
    void DrawNavItem(const DRAWITEMSTRUCT* dis);
    void DrawColorButton(const DRAWITEMSTRUCT* dis);
    bool PickColorDialog(uint32_t& inOutRgb);
    bool IsEffectChecked(int pageIdx) const;
    bool ToggleEffectChecked(int pageIdx);

    int S(int px) const;
    HWND AddLabel(const wchar_t* text, int x, int y, int w, int h, HFONT font, DWORD extraStyle = 0, int id = 0);
    HWND AddCheckbox(const wchar_t* text, int x, int y, int w, int h, int id, bool checked);
    HWND AddButton(const wchar_t* text, int x, int y, int w, int h, int id);
    HWND AddColorRow(const wchar_t* label, int x, int y, int w, int buttonId);
    HWND AddComboBox(const wchar_t* label, int x, int y, int w, int id,
                     const std::vector<const wchar_t*>& items, int selectedIndex);
    SliderBinding AddSliderRow(const wchar_t* title, const wchar_t* minHint, const wchar_t* maxHint,
                               int x, int y, int w, int sliderId,
                               int minVal, int maxVal, int curVal, int tickFreq,
                               const wchar_t* initialValueText);
    void UpdateValueLabel(int sliderId, const wchar_t* text);

    AppConfig& config_;
    SettingsCallbacks cb_;

    HWND hwnd_ = nullptr;
    HWND navList_ = nullptr;
    HWND rightPanel_ = nullptr;
    HICON appIcon_ = nullptr;
    UINT dpi_ = 96;
    Page currentPage_ = Page::AllSettings;
    bool updatingControls_ = false;

    int contentHeightPx_ = 0;
    int scrollY_ = 0;
    COLORREF customColors_[16]{};

    HFONT fontTitle_ = nullptr;
    HFONT fontSection_ = nullptr;
    HFONT fontBody_ = nullptr;
    HFONT fontBodyBold_ = nullptr;
    HFONT fontMuted_ = nullptr;

    HBRUSH brushBg_ = nullptr;
    HBRUSH brushSidebar_ = nullptr;

    std::vector<HWND> pageControls_;
    std::vector<SliderBinding> sliders_;
};

} // namespace winvfx
