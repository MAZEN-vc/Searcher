#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace searcher {

struct SnapRect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    int width() const { return right - left; }
    int height() const { return bottom - top; }
    int centerX() const { return left + width() / 2; }
    int centerY() const { return top + height() / 2; }
    bool operator==(const SnapRect&) const = default;
};

enum class GuideOrientation {
    Vertical,   // constant X, spans Y [spanStart, spanEnd)
    Horizontal  // constant Y, spans X [spanStart, spanEnd)
};

enum class GuideKind {
    ScreenCenter,
    PeerWidget,
    SafeMargin,
    ScreenEdge
};

struct AlignmentGuide {
    GuideOrientation orientation = GuideOrientation::Vertical;
    GuideKind kind = GuideKind::ScreenCenter;
    int position = 0;   // screen X (Vertical) or screen Y (Horizontal)
    int spanStart = 0;  // screen Y start (Vertical) or screen X start (Horizontal)
    int spanEnd = 0;    // screen Y end (Vertical) or screen X end (Horizontal)

    bool operator==(const AlignmentGuide&) const = default;
};

struct SnapOptions {
    int thresholdPx = 7;     // tight magnetic threshold (6-8 DIP scaled to px)
    int safeMarginPx = 24;   // container safe margin (matches positionWidgetWindow's 24 DIP)
    bool snapEnabled = true; // set false while Alt (VK_MENU) is held
};

struct SnapResult {
    SnapRect snappedRect{};
    bool snappedX = false;
    bool snappedY = false;
    std::vector<AlignmentGuide> guides;
};

struct GuideLineStyle {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 115; // strictly within 35%-55% opacity (89..140)
    bool dashed = false;

    bool operator==(const GuideLineStyle&) const = default;
};

SnapResult computeWidgetSnap(
    const SnapRect& candidate,
    const SnapRect& workArea,
    const std::vector<SnapRect>& peerWidgets,
    const SnapOptions& options);

GuideLineStyle resolveAlignmentGuideStyle(
    std::string_view accentHex,
    bool darkMode,
    GuideKind kind);

}  // namespace searcher
