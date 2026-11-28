#include "app/window_backdrop.hpp"

#include <dwmapi.h>

namespace searcher {
namespace {

enum class AccentState : int {
    Disabled = 0,
    EnableGradient = 1,
    EnableTransparentGradient = 2,
    EnableBlurBehind = 3,
    EnableAcrylicBlurBehind = 4,
    EnableHostBackdrop = 5,
    InvalidState = 6,
};

struct AccentPolicy {
    int accentState = 0;
    int accentFlags = 0;
    DWORD gradientColor = 0;  // 0xAABBGGRR
    int animationId = 0;
};

struct WindowCompositionAttribData {
    int attrib = 0;
    void* pvData = nullptr;
    size_t cbData = 0;
};

constexpr int kWcaAccentPolicy = 19;
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwaBorderColor = 34;
constexpr DWORD kDwmwaSystemBackdropType = 38;
constexpr DWORD kDwmwaColorNone = 0xFFFFFFFEu;
constexpr DWORD kDwmwaColorDefault = 0xFFFFFFFFu;

using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, WindowCompositionAttribData*);

SetWindowCompositionAttributeFn resolveSetWindowCompositionAttribute() {
    static const SetWindowCompositionAttributeFn fn = []() -> SetWindowCompositionAttributeFn {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32 == nullptr) {
            user32 = LoadLibraryW(L"user32.dll");
        }
        if (user32 == nullptr) {
            return nullptr;
        }
        return reinterpret_cast<SetWindowCompositionAttributeFn>(
            GetProcAddress(user32, "SetWindowCompositionAttribute"));
    }();
    return fn;
}

bool setAccentPolicy(HWND hwnd, AccentState state, int flags, DWORD abgrColor) {
    const auto fn = resolveSetWindowCompositionAttribute();
    if (fn == nullptr) {
        return false;
    }
    AccentPolicy policy{};
    policy.accentState = static_cast<int>(state);
    policy.accentFlags = flags;
    policy.gradientColor = abgrColor;
    policy.animationId = 0;

    WindowCompositionAttribData data{};
    data.attrib = kWcaAccentPolicy;
    data.pvData = &policy;
    data.cbData = sizeof(policy);
    return fn(hwnd, &data) != FALSE;
}

DWORD makeAbgr(BYTE a, BYTE r, BYTE g, BYTE b) {
    return (static_cast<DWORD>(a) << 24) |
           (static_cast<DWORD>(b) << 16) |
           (static_cast<DWORD>(g) << 8) |
           static_cast<DWORD>(r);
}

DWORD computeAcrylicTintAbgr(const BackdropOptions& options) {
    BYTE defaultAlpha = options.darkTheme ? static_cast<BYTE>(0x20) : static_cast<BYTE>(0x24);
    if (options.material == BackdropMaterial::TransparentTint) {
        defaultAlpha = options.darkTheme ? static_cast<BYTE>(0x6E) : static_cast<BYTE>(0x88);
    }
    const BYTE tintAlpha = options.acrylicTintAlpha != 0
        ? options.acrylicTintAlpha
        : defaultAlpha;
    return options.darkTheme
        ? makeAbgr(tintAlpha, 14, 20, 32)
        : makeAbgr(tintAlpha, 244, 248, 252);
}

}  // namespace

void updateWindowBackdropAccentOnly(HWND hwnd, const BackdropOptions& options) {
    if (hwnd == nullptr) {
        return;
    }
    AccentState state = AccentState::Disabled;
    if (options.material == BackdropMaterial::Acrylic) {
        state = AccentState::EnableAcrylicBlurBehind;
    } else if (options.material == BackdropMaterial::BlurBehind) {
        state = AccentState::EnableBlurBehind;
    } else if (options.material == BackdropMaterial::TransparentTint) {
        state = AccentState::EnableTransparentGradient;
    } else {
        return;
    }
    setAccentPolicy(hwnd, state, 2, computeAcrylicTintAbgr(options));
}

void applyWindowBackdrop(HWND hwnd, const BackdropOptions& options) {
    if (hwnd == nullptr) {
        return;
    }

    const DWMNCRENDERINGPOLICY ncPolicy = DWMNCRP_ENABLED;
    DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &ncPolicy, sizeof(ncPolicy));

    const BOOL immersiveDark = options.darkTheme ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &immersiveDark, sizeof(immersiveDark));

    const DWM_WINDOW_CORNER_PREFERENCE corner =
        options.roundedCorners ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &corner, sizeof(corner));

    const DWORD borderColor = options.hideNativeBorder ? kDwmwaColorNone : kDwmwaColorDefault;
    DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderColor, sizeof(borderColor));

    if (options.material == BackdropMaterial::Acrylic ||
        options.material == BackdropMaterial::BlurBehind) {
        // CRITICAL on Win11 24H2/26H2: Do NOT extend the frame with {-1,-1,-1,-1} and do NOT
        // use DWMSBT_AUTO, otherwise DWM attaches its opaque #202020 inactive window sheet
        // behind unfocused desktop widgets. Instead:
        // 1. Reset frame margins to {0, 0, 0, 0}
        // 2. Disable Win11 system backdrop sheet (DWMSBT_NONE)
        // 3. Enable per-pixel alpha transparency on the HWND via DwmEnableBlurBehindWindow
        //    with a 1x1 off-client region
        // 4. Apply WCA_ACCENT_POLICY (ACCENT_ENABLE_ACRYLICBLURBEHIND = 4 or BLURBEHIND = 3)
        const MARGINS zeroMargins{0, 0, 0, 0};
        DwmExtendFrameIntoClientArea(hwnd, &zeroMargins);

        const DWM_SYSTEMBACKDROP_TYPE noneBackdrop = DWMSBT_NONE;
        DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &noneBackdrop, sizeof(noneBackdrop));

        HRGN blurRgn = CreateRectRgn(-2, -2, -1, -1);
        DWM_BLURBEHIND bb{};
        bb.dwFlags = DWM_BB_ENABLE | (blurRgn != nullptr ? DWM_BB_BLURREGION : 0);
        bb.fEnable = TRUE;
        bb.hRgnBlur = blurRgn;
        bb.fTransitionOnMaximized = FALSE;
        DwmEnableBlurBehindWindow(hwnd, &bb);
        if (blurRgn != nullptr) {
            DeleteObject(blurRgn);
        }

        // Subtle base tint so the blurred desktop wallpaper shines through vividly and WebView2 CSS
        // controls the frosted glass tint & opacity smoothly
        const DWORD tintAbgr = computeAcrylicTintAbgr(options);

        const AccentState state = (options.material == BackdropMaterial::Acrylic)
            ? AccentState::EnableAcrylicBlurBehind
            : AccentState::EnableBlurBehind;

        if (!setAccentPolicy(hwnd, state, 2, tintAbgr)) {
            const MARGINS fallbackMargins{-1, -1, -1, -1};
            DwmExtendFrameIntoClientArea(hwnd, &fallbackMargins);
            const DWM_SYSTEMBACKDROP_TYPE fallbackBackdrop = DWMSBT_TRANSIENTWINDOW;
            DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &fallbackBackdrop, sizeof(fallbackBackdrop));
        }
        return;
    }

    // Disable DwmEnableBlurBehindWindow when switching to Mica or Solid
    DWM_BLURBEHIND disableBb{};
    disableBb.dwFlags = DWM_BB_ENABLE;
    disableBb.fEnable = FALSE;
    DwmEnableBlurBehindWindow(hwnd, &disableBb);

    if (options.material == BackdropMaterial::Mica) {
        setAccentPolicy(hwnd, AccentState::Disabled, 0, 0);
        const MARGINS margins{-1, -1, -1, -1};
        DwmExtendFrameIntoClientArea(hwnd, &margins);

        const DWM_SYSTEMBACKDROP_TYPE micaBackdrop = DWMSBT_MAINWINDOW;
        DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &micaBackdrop, sizeof(micaBackdrop));
        return;
    }

    // Solid / None
    setAccentPolicy(hwnd, AccentState::Disabled, 0, 0);
    const DWM_SYSTEMBACKDROP_TYPE noneBackdrop = DWMSBT_NONE;
    DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &noneBackdrop, sizeof(noneBackdrop));
    const MARGINS shadowMargins{0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(hwnd, &shadowMargins);
}

}  // namespace searcher
