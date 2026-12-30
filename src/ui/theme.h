#pragma once

#include <windows.h>

namespace iv {

// 画像の周りとタイルの配色。ハイコントラストでは、システムの色に従う。
inline constexpr COLORREF kDarkBackground = RGB(32, 32, 32);
inline constexpr COLORREF kDarkText = RGB(240, 240, 240);

inline bool HighContrast()
{
    HIGHCONTRASTW info{sizeof info};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof info, &info, 0) && (info.dwFlags & HCF_HIGHCONTRASTON);
}

} // namespace iv
