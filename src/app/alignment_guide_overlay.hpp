#pragma once

#include "app/alignment_guides.hpp"

#include <windows.h>

#include <array>
#include <string_view>
#include <vector>

namespace searcher {

class AlignmentGuideOverlay {
public:
    static constexpr size_t kMaxStrips = 4;

    AlignmentGuideOverlay() = default;
    ~AlignmentGuideOverlay();

    AlignmentGuideOverlay(const AlignmentGuideOverlay&) = delete;
    AlignmentGuideOverlay& operator=(const AlignmentGuideOverlay&) = delete;

    void initialize(HINSTANCE hInstance);
    void update(
        HWND widgetHwnd,
        const std::vector<AlignmentGuide>& guides,
        const SnapRect& workArea,
        std::string_view accentHex,
        bool darkMode,
        UINT dpi);
    void hide();
    void destroy();

    bool isVisible() const;
    bool ownsHwnd(HWND hwnd) const;

private:
    struct StripWindow {
        HWND hwnd = nullptr;
        bool visible = false;
        bool hasSurface = false;
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        int dashLenPx = 0;
        GuideLineStyle style{};
    };

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    bool ensureClassRegistered();
    bool ensureStripCreated(StripWindow& strip);
    bool uploadStripBitmap(
        StripWindow& strip,
        int x,
        int y,
        int w,
        int h,
        const GuideLineStyle& style,
        int dashLenPx);

    HINSTANCE hInstance_ = nullptr;
    bool classRegistered_ = false;
    std::array<StripWindow, kMaxStrips> strips_{};
};

}  // namespace searcher
