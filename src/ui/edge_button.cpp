#include "ui/edge_button.h"

#include "core/layout.h"
#include "platform/handles.h"
#include "ui/icon_font.h"
#include "ui/resource.h"
#include "ui/theme.h"

#include <windowsx.h>

#include <algorithm>
#include <cstdint>

namespace iv {

namespace {

// 96 DPI 基準
constexpr int kWidth = 72;
constexpr int kIconSize = 24, kTextSize = 16, kGap = 8, kLineHeight = 22;
constexpr uint32_t kOpacity = 191, kPressedOpacity = 242; // 75% と 95%
constexpr wchar_t kCancelGlyph = 0xE711;

} // namespace

EdgeButton::EdgeButton(HWND parent, int command) : command_(command)
{
    Create(L"ImageViewerEdgeButton", LoadText(IDS_UNREGISTER_NAME).c_str(), WS_CHILD | WS_CLIPSIBLINGS, WS_EX_LAYERED, parent, 0, 0);
}

int EdgeButton::Width() const { return ScaleForDpi(kWidth, GetDpiForWindow(hwnd_)); }

void EdgeButton::Place(int right, int height, bool visible)
{
    const int width = Width();
    SetWindowPos(hwnd_, HWND_TOP, right - width, 0, width, std::max(height, 0), SWP_NOACTIVATE | (visible ? 0 : SWP_HIDEWINDOW));
    if (!visible) {
        if (pressed_) ReleaseCapture();
        return;
    }
    if (drawn_.cx != width || drawn_.cy != height) Draw(); // 出す前に描く
    ShowWindow(hwnd_, SW_SHOWNA);
}

void EdgeButton::Rebuild()
{
    drawn_ = {};
    if (IsWindowVisible(hwnd_)) Draw();
}

void EdgeButton::Press(bool pressed, bool inside)
{
    if (pressed == pressed_ && inside == inside_) return;
    pressed_ = pressed;
    inside_ = inside;
    Draw();
}

std::optional<LRESULT> EdgeButton::OnMessage(UINT message, WPARAM, LPARAM lParam)
{
    const auto inside = [&] {
        RECT client{};
        GetClientRect(hwnd_, &client);
        return PtInRect(&client, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}) != FALSE;
    };
    switch (message) {
    case WM_LBUTTONDOWN: // 選択(フォーカス)は、画像に残す
        if (clickedAt_ && GetTickCount64() - clickedAt_ < GetDoubleClickTime()) return 0; // ダブルクリックで、次のフォルダーまで外さない
        SetCapture(hwnd_);
        Press(true, true);
        return 0;
    case WM_MOUSEMOVE:
        if (pressed_) Press(true, inside());
        return 0;
    case WM_LBUTTONUP: {
        const bool clicked = pressed_ && inside();
        if (pressed_) ReleaseCapture();
        if (!clicked) return 0;
        clickedAt_ = GetTickCount64();
        if (!PostMessageW(GetParent(hwnd_), WM_COMMAND, static_cast<WPARAM>(command_), 0)) LogFailure("PostMessageW", GetLastError());
        return 0;
    }
    case WM_CAPTURECHANGED: Press(false, false); return 0;
    default: return std::nullopt;
    }
}

void EdgeButton::Draw()
{
    RECT client{};
    GetClientRect(hwnd_, &client);
    drawn_ = {};
    if (client.right <= 0 || client.bottom <= 0) return;
    const UINT dpi = GetDpiForWindow(hwnd_);
    const UniqueMemoryDc dc(CreateCompatibleDC(nullptr));
    BITMAPINFO info{};
    info.bmiHeader = {sizeof info.bmiHeader, client.right, -client.bottom, 1, 32, BI_RGB};
    void* bits = nullptr;
    const UniqueBitmap bitmap(CreateDIBSection(dc.Get(), &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!dc || !bitmap) return LogFailure("CreateDIBSection", GetLastError());

    // 黒の上に白で描き、濃さを文字の不透明度とする
    const size_t count = static_cast<size_t>(client.right) * static_cast<size_t>(client.bottom);
    auto* pixels = static_cast<uint32_t*>(bits);
    std::fill_n(pixels, count, 0u);
    const SelectScope selectBitmap(dc.Get(), bitmap.Get());
    SetTextColor(dc.Get(), RGB(255, 255, 255));
    SetBkMode(dc.Get(), TRANSPARENT);
    const int icon = ScaleForDpi(kIconSize, dpi), gap = ScaleForDpi(kGap, dpi), line = ScaleForDpi(kLineHeight, dpi);
    int top = (static_cast<int>(client.bottom) - icon - gap - 2 * line) / 2;
    const auto draw = [&](const std::wstring& text, const wchar_t* face, int size, int weight, int height) {
        const UniqueFont font(CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face));
        const SelectScope selectFont(dc.Get(), font.Get());
        RECT place{0, top, client.right, top + height};
        DrawTextW(dc.Get(), text.c_str(), -1, &place, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
        top += height;
    };
    NONCLIENTMETRICSW metrics{sizeof metrics};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi);
    const wchar_t *iconFace = IconFontName(), *textFace = metrics.lfMessageFont.lfFaceName;
    draw(*iconFace ? std::wstring(1, kCancelGlyph) : L"×", *iconFace ? iconFace : textFace, icon, FW_NORMAL, icon);
    top += gap;
    for (const UINT text : {IDS_UNREGISTER_FIRST, IDS_UNREGISTER_SECOND}) draw(LoadText(text), textFace, ScaleForDpi(kTextSize, dpi), FW_SEMIBOLD, line);
    GdiFlush();

    const bool highContrast = HighContrast(), pressed = pressed_ && inside_;
    const COLORREF back = highContrast ? GetSysColor(pressed ? COLOR_HIGHLIGHT : COLOR_WINDOW) : pressed ? kMarkBackground : RGB(0, 0, 0);
    const COLORREF fore = highContrast ? GetSysColor(pressed ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT) : RGB(255, 255, 255);
    const uint32_t opacity = highContrast ? 255 : pressed ? kPressedOpacity : kOpacity;
    const auto blend = [&](uint32_t coverage) { // 色は乗算済みで入れる
        const uint32_t under = opacity * (255 - coverage) / 255;
        const auto channel = [&](uint32_t b, uint32_t f) { return (b * under + f * coverage) / 255; };
        return (under + coverage) << 24 | channel(GetRValue(back), GetRValue(fore)) << 16 | channel(GetGValue(back), GetGValue(fore)) << 8 | channel(GetBValue(back), GetBValue(fore));
    };
    const uint32_t plain = blend(0);
    for (size_t i = 0; i < count; ++i) pixels[i] = pixels[i] & 0xFF ? blend(pixels[i] & 0xFF) : plain;

    SIZE size{client.right, client.bottom};
    POINT origin{};
    BLENDFUNCTION function{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(hwnd_, nullptr, nullptr, &size, dc.Get(), &origin, 0, &function, ULW_ALPHA)) return LogFailure("UpdateLayeredWindow", GetLastError());
    drawn_ = size;
}

} // namespace iv
