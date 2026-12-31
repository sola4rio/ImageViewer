#pragma once

#include "core/layout.h"

#include <windows.h>

namespace iv {

// 画像の周りとタイルの配色。ハイコントラストでは、システムの色に従う。
inline constexpr COLORREF kDarkBackground = RGB(32, 32, 32);
inline constexpr COLORREF kDarkText = RGB(240, 240, 240);
// キーボードで選んでいるボタンの枠。背景との明暗の比を 3 以上にする
inline constexpr COLORREF kFocusOnDark = RGB(96, 205, 255);
inline constexpr COLORREF kFocusOnLight = RGB(0, 95, 184);
inline constexpr int kFocusFrameWidth = 3; // 96 DPI 基準
// 現在位置の横棒。画像の上では、明るい画像でも暗い画像でも見えるように、暗い下地に重ねる
inline constexpr int kPositionLeast = 4;    // 96 DPI 基準
inline constexpr COLORREF kPositionTrack = RGB(200, 200, 200);

// 削除の印。白い文字との明暗の比は 5.6
inline constexpr COLORREF kMarkBackground = RGB(196, 43, 28);
inline constexpr COLORREF kMarkText = RGB(255, 255, 255);

// 終わったことの知らせ。白い文字との明暗の比は 5.4
inline constexpr COLORREF kDoneBackground = RGB(16, 124, 16);
inline constexpr COLORREF kDoneText = RGB(255, 255, 255);

inline bool HighContrast()
{
    HIGHCONTRASTW info{sizeof info};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof info, &info, 0) && (info.dwFlags & HCF_HIGHCONTRASTON);
}

// 内側へ向かって、太さ width の枠を描く
inline void DrawFrame(HDC dc, const RECT& outer, int width, COLORREF color)
{
    RECT inner = outer;
    InflateRect(&inner, -width, -width);
    SetDCBrushColor(dc, color);
    for (const RECT& side : {RECT{outer.left, outer.top, outer.right, inner.top}, RECT{outer.left, inner.bottom, outer.right, outer.bottom},
                             RECT{outer.left, inner.top, inner.left, inner.bottom}, RECT{inner.right, inner.top, outer.right, inner.bottom}})
        FillRect(dc, &side, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

// parent の子 control の外側に、太い枠を描く。標準の部品は、選ばれたときの色の変化が淡くて見分けにくい。
inline void DrawFocusFrame(HDC dc, HWND parent, HWND control, COLORREF color)
{
    constexpr int kGap = 2; // 96 DPI 基準。部品と枠の間
    RECT frame{};
    GetWindowRect(control, &frame);
    MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&frame), 2);
    const UINT dpi = GetDpiForWindow(parent);
    const int width = ScaleForDpi(kFocusFrameWidth, dpi), margin = ScaleForDpi(kGap, dpi) + width;
    InflateRect(&frame, margin, margin);
    DrawFrame(dc, frame, width, HighContrast() ? GetSysColor(COLOR_HIGHLIGHT) : color);
}

} // namespace iv
