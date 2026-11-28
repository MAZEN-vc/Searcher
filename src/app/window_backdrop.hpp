#pragma once

#include <windows.h>

namespace searcher {

enum class BackdropMaterial {
    None,
    Acrylic,
    BlurBehind,
    TransparentTint,
    Mica,
};

struct BackdropOptions {
    BackdropMaterial material = BackdropMaterial::Acrylic;
    bool darkTheme = true;
    bool roundedCorners = true;
    bool hideNativeBorder = true;
    // Optional alpha byte (1..254) for Acrylic/BlurBehind tint. 0 uses theme default.
    BYTE acrylicTintAlpha = 0;
};

void applyWindowBackdrop(HWND hwnd, const BackdropOptions& options);
void updateWindowBackdropAccentOnly(HWND hwnd, const BackdropOptions& options);

}  // namespace searcher
