#pragma once

#include <windows.h>

namespace iv {

// 画像の周りとタイルの配色。ハイコントラストでは、システムの色に従う。
inline constexpr COLORREF kDarkBackground = RGB(32, 32, 32);
inline constexpr COLORREF kDarkText = RGB(240, 240, 240);
// キーボードで選んでいるボタンの枠。背景との明暗の比を 3 以上にする
inline constexpr COLORREF kFocusOnDark = RGB(96, 205, 255);
inline constexpr COLORREF kFocusOnLight = RGB(0, 95, 184);

inline bool HighContrast()
{
    HIGHCONTRASTW info{sizeof info};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof info, &info, 0) && (info.dwFlags & HCF_HIGHCONTRASTON);
}

} // namespace iv
