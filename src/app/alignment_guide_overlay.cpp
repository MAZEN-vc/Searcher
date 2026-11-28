#include "app/alignment_guide_overlay.hpp"

#include <dwmapi.h>

#include <algorithm>
#include <cstdint>

namespace searcher {
namespace {

constexpr wchar_t kOverlayClassName[] = L"SearcherAlignmentGuideOverlayClass";

bool isZOrderMatching(HWND stripHwnd, HWND insertAfter) {
    HWND prev = GetWindow(stripHwnd, GW_HWNDPREV);
    if (insertAfter == HWND_TOP) {
        if (prev == nullptr) {
            return true;
        }
        const LONG_PTR prevEx = GetWindowLongPtrW(prev, GWL_EXSTYLE);
        return (prevEx & WS_EX_TOPMOST) != 0;
    }
    return prev == insertAfter;
}

}  // namespace

AlignmentGuideOverlay::~AlignmentGuideOverlay() {
    destroy();
}

void AlignmentGuideOverlay::initialize(HINSTANCE hInstance) {
    hInstance_ = hInstance;
}

LRESULT CALLBACK AlignmentGuideOverlay::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;

        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (mmi != nullptr) {
                mmi->ptMinTrackSize.x = 1;
                mmi->ptMinTrackSize.y = 1;
            }
            return 0;
        }

        case WM_DPICHANGED:
            return 0;

        case WM_ERASEBKGND:
            return 1;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool AlignmentGuideOverlay::ensureClassRegistered() {
    if (classRegistered_) {
        return true;
    }
    if (hInstance_ == nullptr) {
        hInstance_ = GetModuleHandleW(nullptr);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &AlignmentGuideOverlay::wndProc;
    wc.hInstance = hInstance_;
    wc.lpszClassName = kOverlayClassName;

    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    classRegistered_ = true;
    return true;
}

bool AlignmentGuideOverlay::ensureStripCreated(StripWindow& strip) {
    if (strip.hwnd != nullptr && IsWindow(strip.hwnd)) {
        return true;
    }
    if (!ensureClassRegistered()) {
        return false;
    }

    constexpr DWORD exStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    constexpr DWORD style = WS_POPUP;

    strip.hwnd = CreateWindowExW(
        exStyle,
        kOverlayClassName,
        L"",
        style,
        0,
        0,
        1,
        1,
        nullptr,
        nullptr,
        hInstance_,
        nullptr);
    if (strip.hwnd == nullptr) {
        return false;
    }

    const BOOL forceDisableTransitions = TRUE;
    DwmSetWindowAttribute(
        strip.hwnd,
        3 /*DWMWA_TRANSITIONS_FORCEDISABLED*/,
        &forceDisableTransitions,
        sizeof(forceDisableTransitions));

    const BOOL excludeFromPeek = TRUE;
    DwmSetWindowAttribute(
        strip.hwnd,
        12 /*DWMWA_EXCLUDED_FROM_PEEK*/,
        &excludeFromPeek,
        sizeof(excludeFromPeek));

    strip.visible = false;
    strip.hasSurface = false;
    return true;
}

bool AlignmentGuideOverlay::uploadStripBitmap(
    StripWindow& strip,
    int x,
    int y,
    int w,
    int h,
    const GuideLineStyle& style,
    int dashLenPx) {
    if (strip.hwnd == nullptr || w <= 0 || h <= 0) {
        return false;
    }

    HDC screenDc = GetDC(nullptr);
    if (screenDc == nullptr) {
        return false;
    }

    HDC memDc = CreateCompatibleDC(screenDc);
    if (memDc == nullptr) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib == nullptr || bits == nullptr) {
        if (dib != nullptr) {
            DeleteObject(dib);
        }
        DeleteDC(memDc);
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    const uint32_t a = style.a;
    const uint32_t pr = (static_cast<uint32_t>(style.r) * a + 127u) / 255u;
    const uint32_t pg = (static_cast<uint32_t>(style.g) * a + 127u) / 255u;
    const uint32_t pb = (static_cast<uint32_t>(style.b) * a + 127u) / 255u;
    const uint32_t premulPixel = (a << 24) | (pr << 16) | (pg << 8) | pb;

    auto* pixels = static_cast<uint32_t*>(bits);
    const int count = w * h;
    if (dashLenPx > 0) {
        for (int i = 0; i < count; ++i) {
            pixels[i] = (((i / dashLenPx) % 2) == 1) ? 0u : premulPixel;
        }
    } else {
        std::fill_n(pixels, count, premulPixel);
    }

    HGDIOBJ oldBmp = SelectObject(memDc, dib);

    POINT dstPt{x, y};
    SIZE sz{w, h};
    POINT srcPt{0, 0};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;

    const BOOL updated = UpdateLayeredWindow(
        strip.hwnd,
        screenDc,
        &dstPt,
        &sz,
        memDc,
        &srcPt,
        0,
        &bf,
        ULW_ALPHA);

    SelectObject(memDc, oldBmp);
    DeleteObject(dib);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);

    if (!updated) {
        return false;
    }

    strip.x = x;
    strip.y = y;
    strip.width = w;
    strip.height = h;
    strip.dashLenPx = dashLenPx;
    strip.style = style;
    strip.hasSurface = true;
    return true;
}

void AlignmentGuideOverlay::update(
    HWND widgetHwnd,
    const std::vector<AlignmentGuide>& guides,
    const SnapRect& workArea,
    std::string_view accentHex,
    bool darkMode,
    UINT dpi) {
    if (guides.empty() || widgetHwnd == nullptr || workArea.width() <= 0 || workArea.height() <= 0) {
        hide();
        return;
    }

    HWND insertAfter = HWND_TOP;
    HWND prev = GetWindow(widgetHwnd, GW_HWNDPREV);
    while (prev != nullptr && ownsHwnd(prev)) {
        prev = GetWindow(prev, GW_HWNDPREV);
    }
    if (prev != nullptr) {
        const LONG_PTR prevEx = GetWindowLongPtrW(prev, GWL_EXSTYLE);
        if ((prevEx & WS_EX_TOPMOST) == 0) {
            insertAfter = prev;
        }
    }

    HWND currentInsertAfter = insertAfter;
    size_t activeCount = 0;
    const size_t limit = std::min(guides.size(), kMaxStrips);

    for (size_t i = 0; i < limit; ++i) {
        const AlignmentGuide& g = guides[i];
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;

        if (g.orientation == GuideOrientation::Vertical) {
            x = std::clamp(g.position, workArea.left, workArea.right - 1);
            y = std::clamp(g.spanStart, workArea.top, workArea.bottom);
            const int yEnd = std::clamp(g.spanEnd, y, workArea.bottom);
            w = 1;
            h = yEnd - y;
        } else {
            y = std::clamp(g.position, workArea.top, workArea.bottom - 1);
            x = std::clamp(g.spanStart, workArea.left, workArea.right);
            const int xEnd = std::clamp(g.spanEnd, x, workArea.right);
            w = xEnd - x;
            h = 1;
        }

        if (w <= 0 || h <= 0) {
            continue;
        }

        StripWindow& strip = strips_[activeCount];
        if (!ensureStripCreated(strip)) {
            continue;
        }

        const GuideLineStyle style = resolveAlignmentGuideStyle(accentHex, darkMode, g.kind);
        const UINT effectiveDpi = (dpi == 0) ? 96 : dpi;
        const int dashLenPx = style.dashed
            ? std::max(3, MulDiv(4, static_cast<int>(effectiveDpi), 96))
            : 0;

        const bool surfaceMatches =
            strip.hasSurface &&
            strip.width == w &&
            strip.height == h &&
            strip.style == style &&
            strip.dashLenPx == dashLenPx;

        bool surfaceUpdated = false;
        if (!surfaceMatches) {
            if (!uploadStripBitmap(strip, x, y, w, h, style, dashLenPx)) {
                continue;
            }
            surfaceUpdated = true;
        }

        const bool posChanged = (strip.x != x || strip.y != y);
        const bool zOrderOk = strip.visible && isZOrderMatching(strip.hwnd, currentInsertAfter);
        const bool needsShow = !strip.visible;
        const bool needsMove = posChanged && !surfaceUpdated;

        if (needsShow || needsMove || !zOrderOk) {
            UINT flags = SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
            if (!needsMove) {
                flags |= SWP_NOMOVE;
            }
            if (zOrderOk) {
                flags |= SWP_NOZORDER;
            }
            if (needsShow) {
                flags |= SWP_SHOWWINDOW;
            }
            SetWindowPos(strip.hwnd, currentInsertAfter, x, y, 0, 0, flags);
            if (needsMove) {
                strip.x = x;
                strip.y = y;
            }
            if (needsShow) {
                strip.visible = true;
            }
        }

        currentInsertAfter = strip.hwnd;
        ++activeCount;
    }

    for (size_t j = activeCount; j < kMaxStrips; ++j) {
        StripWindow& strip = strips_[j];
        if (strip.hwnd != nullptr && strip.visible) {
            ShowWindow(strip.hwnd, SW_HIDE);
            strip.visible = false;
        }
    }
}

void AlignmentGuideOverlay::hide() {
    for (auto& strip : strips_) {
        if (strip.hwnd != nullptr && strip.visible) {
            ShowWindow(strip.hwnd, SW_HIDE);
            strip.visible = false;
        }
    }
}

void AlignmentGuideOverlay::destroy() {
    for (auto& strip : strips_) {
        if (strip.hwnd != nullptr && IsWindow(strip.hwnd)) {
            DestroyWindow(strip.hwnd);
        }
        strip = StripWindow{};
    }
}

bool AlignmentGuideOverlay::isVisible() const {
    for (const auto& strip : strips_) {
        if (strip.visible) {
            return true;
        }
    }
    return false;
}

bool AlignmentGuideOverlay::ownsHwnd(HWND hwnd) const {
    if (hwnd == nullptr) {
        return false;
    }
    for (const auto& strip : strips_) {
        if (strip.hwnd == hwnd) {
            return true;
        }
    }
    return false;
}

}  // namespace searcher
