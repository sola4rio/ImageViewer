#include "ui/bottom_bar.h"

#include "core/layout.h"
#include "ui/resource.h"
#include "ui/theme.h"

#include <algorithm>
#include <iterator>

namespace iv {

namespace {

// 96 DPI 基準
constexpr int kHeight = 44;
constexpr int kIconSize = 20;
constexpr int kButtonSize = 36;
constexpr int kLabelPadding = 8;
constexpr int kPositionHeight = 4; // ボタンの上の余白に収まる

constexpr int kPageCommand = 1, kZoomCommand = 2; // ページ番号と倍率を置く空き
constexpr wchar_t kGlyphs[] = {0xE838, 0xE76B, 0xE76C, 0xE740, 0xE73F, 0xE71F, 0xE8A3, 0xE8A9, 0xE72C, 0xE713, 0xE8CB, 0xE81C}; // 開く、前へ、次へ、全画面、全画面の解除、縮小、拡大、一覧、すべて再読み込み、設定、並べ替え、履歴
constexpr int kExitFullscreenIcon = 4;

class SelectScope {
public:
    SelectScope(HDC dc, HGDIOBJ object) : dc_(dc), previous_(SelectObject(dc, object)) {}
    ~SelectScope() { SelectObject(dc_, previous_); }
    SelectScope(const SelectScope&) = delete;
    SelectScope& operator=(const SelectScope&) = delete;

private:
    HDC dc_;
    HGDIOBJ previous_;
};

// Windows 11 と Windows 10 の標準アイコンフォント。どちらもなければ空
const wchar_t* IconFontName()
{
    const UniqueMemoryDc dc(CreateCompatibleDC(nullptr));
    for (const wchar_t* name : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}) {
        LOGFONTW font{};
        font.lfCharSet = DEFAULT_CHARSET;
        wcscpy_s(font.lfFaceName, name);
        bool found = false;
        EnumFontFamiliesExW(dc.Get(), &font, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM result) {
            *reinterpret_cast<bool*>(result) = true;
            return 0;
        }, reinterpret_cast<LPARAM>(&found), 0);
        if (found) return name;
    }
    return L"";
}

} // namespace

BottomBar::BottomBar(HWND parent)
{
    Create(L"ImageViewerBar", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, WS_EX_CONTROLPARENT, parent, 0, 0);
    Rebuild();
}

int BottomBar::Height() const { return ScaleForDpi(kHeight, GetDpiForWindow(hwnd_)); }

UniqueImageList BottomBar::MakeIcons(int size, COLORREF color) const
{
    const wchar_t* name = IconFontName();
    if (!*name) return {};
    const UniqueFont font(CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                      CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, name));
    const UniqueMemoryDc dc(CreateCompatibleDC(nullptr));
    BITMAPINFO info{};
    info.bmiHeader = {sizeof info.bmiHeader, size, -size, 1, 32, BI_RGB};
    void* bits = nullptr;
    const UniqueBitmap bitmap(CreateDIBSection(dc.Get(), &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    UniqueImageList list(ImageList_Create(size, size, ILC_COLOR32, static_cast<int>(std::size(kGlyphs)), 0));
    if (!font || !dc || !bitmap || !list) return {};

    for (const wchar_t glyph : kGlyphs) {
        auto* pixels = static_cast<uint32_t*>(bits);
        const size_t count = static_cast<size_t>(size) * size;
        std::fill_n(pixels, count, 0u);
        {
            const SelectScope selectBitmap(dc.Get(), bitmap.Get()), selectFont(dc.Get(), font.Get());
            SetTextColor(dc.Get(), RGB(255, 255, 255));
            SetBkMode(dc.Get(), TRANSPARENT);
            RECT r{0, 0, size, size};
            DrawTextW(dc.Get(), &glyph, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
            GdiFlush();
        }
        // 白で描いた濃さを不透明度とし、指定の色を乗算済みで入れる。
        for (size_t i = 0; i < count; ++i) {
            const uint32_t alpha = pixels[i] & 0xFF;
            const auto channel = [alpha](uint32_t c) { return c * alpha / 255; };
            pixels[i] = alpha << 24 | channel(GetRValue(color)) << 16 | channel(GetGValue(color)) << 8 | channel(GetBValue(color));
        }
        if (ImageList_Add(list.Get(), bitmap.Get(), nullptr) < 0) return {};
    }
    return list;
}

void BottomBar::Rebuild()
{
    const UINT dpi = GetDpiForWindow(hwnd_);
    const bool focused = HasFocus();
    if (toolbar_) DestroyWindow(toolbar_);
    toolbar_ = pageLabel_ = zoomLabel_ = nullptr;

    NONCLIENTMETRICSW metrics{sizeof metrics};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi);
    font_.Reset(CreateFontIndirectW(&metrics.lfMessageFont));

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    toolbar_ = CreateWindowExW(0, TOOLBARCLASSNAMEW, nullptr,
                               WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_TABSTOP | TBSTYLE_FLAT | TBSTYLE_LIST | TBSTYLE_TOOLTIPS |
                                   CCS_NODIVIDER | CCS_NORESIZE | CCS_NOPARENTALIGN,
                               0, 0, 0, 0, hwnd_, nullptr, instance, nullptr);
    if (!toolbar_) {
        LogFailure("CreateWindowExW(toolbar)", GetLastError());
        throw std::runtime_error("toolbar");
    }
    SendMessageW(toolbar_, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(toolbar_, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS | TBSTYLE_EX_DOUBLEBUFFER);
    SendMessageW(toolbar_, WM_SETFONT, reinterpret_cast<WPARAM>(font_.Get()), FALSE);

    const int iconSize = ScaleForDpi(kIconSize, dpi);
    icons_ = MakeIcons(iconSize, GetSysColor(COLOR_BTNTEXT));
    disabledIcons_ = MakeIcons(iconSize, GetSysColor(COLOR_GRAYTEXT));
    const bool hasIcons = icons_ && disabledIcons_;
    if (hasIcons) {
        SendMessageW(toolbar_, TB_SETIMAGELIST, 0, reinterpret_cast<LPARAM>(icons_.Get()));
        SendMessageW(toolbar_, TB_SETDISABLEDIMAGELIST, 0, reinterpret_cast<LPARAM>(disabledIcons_.Get()));
    }
    const int buttonSize = ScaleForDpi(kButtonSize, dpi);
    SendMessageW(toolbar_, TB_SETBUTTONSIZE, 0, MAKELPARAM(buttonSize, buttonSize));

    // 文字の幅は、枚数や倍率が変わっても動かないように決める。
    const auto widthOf = [this](std::wstring_view text) {
        const UniqueMemoryDc dc(CreateCompatibleDC(nullptr));
        const SelectScope select(dc.Get(), font_.Get());
        SIZE size{};
        GetTextExtentPoint32W(dc.Get(), text.data(), static_cast<int>(text.size()), &size);
        return static_cast<int>(size.cx);
    };

    // 文字は、アイコンがあるときは表示せず、ツールチップと読み上げに使う。
    const auto button = [hasIcons](int icon, int command, const std::wstring& text) {
        TBBUTTON b{};
        b.iBitmap = hasIcons ? icon : I_IMAGENONE;
        b.idCommand = command;
        b.fsState = TBSTATE_ENABLED;
        b.fsStyle = static_cast<BYTE>(BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_NOPREFIX | (hasIcons ? 0 : BTNS_SHOWTEXT));
        b.iString = reinterpret_cast<INT_PTR>(text.c_str());
        return b;
    };
    const auto space = [](int width, int command) {
        TBBUTTON b{};
        b.iBitmap = width;
        b.idCommand = command;
        b.fsStyle = BTNS_SEP;
        return b;
    };
    const std::wstring open = LoadText(IDS_OPEN), list = LoadText(IDS_LIST), history = LoadText(IDS_HISTORY), reload = LoadText(IDS_RELOAD_ALL), order = LoadText(IDS_ORDER), previous = LoadText(IDS_PREVIOUS), next = LoadText(IDS_NEXT),
                       zoomOut = LoadText(IDS_ZOOM_OUT), zoomIn = LoadText(IDS_ZOOM_IN),
                       settings = LoadText(IDS_SETTINGS), full = LoadText(fullscreen_ ? IDS_EXIT_FULLSCREEN : IDS_FULLSCREEN);
    const int gap = ScaleForDpi(kLabelPadding, dpi);
    const TBBUTTON buttons[] = {
        button(0, IDC_OPEN, open),
        button(7, IDC_LIST, list),
        button(11, IDC_HISTORY, history),
        button(8, IDC_RELOAD_ALL, reload),
        button(10, IDC_ORDER, order),
        space(gap, 0),
        button(1, IDC_PREVIOUS, previous),
        space(widthOf(L"000000/000000") + 2 * gap, kPageCommand),
        button(2, IDC_NEXT, next),
        space(gap, 0),
        button(5, IDC_ZOOM_OUT, zoomOut),
        space(widthOf(L"000%") + 2 * gap, kZoomCommand),
        button(6, IDC_ZOOM_IN, zoomIn),
        space(gap, 0),
        button(fullscreen_ ? kExitFullscreenIcon : 3, IDC_FULLSCREEN, full),
        button(9, IDC_SETTINGS, settings),
    };
    SendMessageW(toolbar_, TB_ADDBUTTONSW, std::size(buttons), reinterpret_cast<LPARAM>(buttons));

    const auto label = [&](const std::wstring& text) {
        const HWND window = CreateWindowExW(0, WC_STATICW, text.c_str(), WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX,
                                            0, 0, 0, 0, toolbar_, nullptr, instance, nullptr);
        if (window) SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(font_.Get()), FALSE);
        return window;
    };
    pageLabel_ = label(page_); // 読み上げの順になるよう、画面の並びどおりに作る
    zoomLabel_ = label(zoom_);
    for (const int command : {IDC_RELOAD_ALL, IDC_ORDER}) SendMessageW(toolbar_, TB_HIDEBUTTON, command, !listButtons_);
    Enable(IDC_LIST, canOpenList_);
    Enable(IDC_PREVIOUS, canMoveBack_);
    Enable(IDC_NEXT, canMoveForward_);
    Enable(IDC_ZOOM_IN, canZoomIn_);
    Enable(IDC_ZOOM_OUT, canZoomOut_);
    Center();
    if (focused) TakeFocus();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void BottomBar::Center()
{
    if (!toolbar_) return;
    RECT client{};
    GetClientRect(hwnd_, &client);
    SIZE ideal{};
    SendMessageW(toolbar_, TB_GETMAXSIZE, 0, reinterpret_cast<LPARAM>(&ideal));
    SetWindowPos(toolbar_, nullptr, std::max(0L, (client.right - ideal.cx) / 2), std::max(0L, (client.bottom - ideal.cy) / 2),
                 ideal.cx, ideal.cy, SWP_NOZORDER | SWP_NOACTIVATE);
    const auto put = [this](HWND label, int command) {
        RECT place{};
        if (label && SendMessageW(toolbar_, TB_GETRECT, command, reinterpret_cast<LPARAM>(&place)))
            SetWindowPos(label, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
    };
    put(pageLabel_, kPageCommand);
    put(zoomLabel_, kZoomCommand);
}

void BottomBar::Enable(int command, bool enabled) { SendMessageW(toolbar_, TB_ENABLEBUTTON, command, enabled); }

void BottomBar::SetZoom(int percent, bool canZoomIn, bool canZoomOut)
{
    const std::wstring zoom = std::to_wstring(percent) + L"%";
    if (zoom != zoom_) {
        zoom_ = zoom;
        SetWindowTextW(zoomLabel_, zoom_.c_str());
    }
    if (canZoomIn != canZoomIn_) Enable(IDC_ZOOM_IN, canZoomIn);
    if (canZoomOut != canZoomOut_) Enable(IDC_ZOOM_OUT, canZoomOut);
    canZoomIn_ = canZoomIn;
    canZoomOut_ = canZoomOut;
}

void BottomBar::SetPage(size_t index, size_t count)
{
    const std::wstring page = count == 0 ? std::wstring() : std::to_wstring(index + 1) + L"/" + std::to_wstring(count);
    if (page != page_) {
        page_ = page;
        SetWindowTextW(pageLabel_, page_.c_str());
    }
    if (index != index_ || count != count_) {
        index_ = index;
        count_ = count;
        const RECT strip = PositionStrip();
        InvalidateRect(hwnd_, &strip, TRUE);
    }
    const bool back = index > 0, forward = index + 1 < count;
    if (back != canMoveBack_) Enable(IDC_PREVIOUS, back);
    if (forward != canMoveForward_) Enable(IDC_NEXT, forward);
    canMoveBack_ = back;
    canMoveForward_ = forward;
}

RECT BottomBar::PositionStrip() const
{
    RECT strip{};
    GetClientRect(hwnd_, &strip);
    strip.bottom = std::min<LONG>(strip.bottom, ScaleForDpi(kPositionHeight, GetDpiForWindow(hwnd_)));
    return strip;
}

// 背景と、上端の現在位置。同じ画素を2度塗らないので、ちらつかない。
void BottomBar::PaintBackground(HDC dc) const
{
    RECT rest{};
    GetClientRect(hwnd_, &rest);
    RECT done = PositionStrip(), track = done;
    done.right = PositionLength(index_, count_, done.right, ScaleForDpi(kPositionLeast, GetDpiForWindow(hwnd_)));
    if (done.right > 0) {
        const bool highContrast = HighContrast();
        track.left = done.right;
        rest.top = done.bottom;
        SetDCBrushColor(dc, highContrast ? GetSysColor(COLOR_HIGHLIGHT) : kFocusOnLight);
        FillRect(dc, &done, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(dc, highContrast ? GetSysColor(COLOR_BTNFACE) : kPositionTrack);
        FillRect(dc, &track, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    FillRect(dc, &rest, GetSysColorBrush(COLOR_BTNFACE));
}

void BottomBar::SetList(bool canOpen)
{
    if (canOpen != canOpenList_) Enable(IDC_LIST, canOpen);
    canOpenList_ = canOpen;
}

void BottomBar::SetListButtons(bool visible)
{
    if (visible == listButtons_) return;
    listButtons_ = visible;
    for (const int command : {IDC_RELOAD_ALL, IDC_ORDER}) SendMessageW(toolbar_, TB_HIDEBUTTON, command, !visible);
    Center();
}

RECT BottomBar::ButtonRect(int command) const
{
    RECT place{};
    SendMessageW(toolbar_, TB_GETRECT, command, reinterpret_cast<LPARAM>(&place));
    MapWindowPoints(toolbar_, nullptr, reinterpret_cast<POINT*>(&place), 2);
    return place;
}

void BottomBar::SetFullscreen(bool fullscreen)
{
    fullscreen_ = fullscreen;
    std::wstring text = LoadText(fullscreen ? IDS_EXIT_FULLSCREEN : IDS_FULLSCREEN);
    TBBUTTONINFOW info{sizeof info};
    info.dwMask = TBIF_TEXT | (icons_ ? TBIF_IMAGE : 0);
    info.pszText = text.data();
    info.iImage = fullscreen ? kExitFullscreenIcon : 3;
    SendMessageW(toolbar_, TB_SETBUTTONINFOW, IDC_FULLSCREEN, reinterpret_cast<LPARAM>(&info));
    Center();
}

void BottomBar::TakeFocus()
{
    SetFocus(toolbar_);
    if (SendMessageW(toolbar_, TB_GETHOTITEM, 0, 0) < 0) SendMessageW(toolbar_, TB_SETHOTITEM, 0, 0);
}

std::optional<LRESULT> BottomBar::OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_SIZE:
        Center();
        InvalidateRect(hwnd_, nullptr, TRUE); // 横棒の長さは、幅で変わる
        return 0;
    case WM_ERASEBKGND:
    case WM_PRINTCLIENT: // 後者は、ツールバーが背景を描くときに来る
        PaintBackground(reinterpret_cast<HDC>(wParam));
        return 1;
    case WM_NOTIFY: {
        const auto& header = *reinterpret_cast<const NMHDR*>(lParam);
        if (header.hwndFrom != toolbar_ || header.code != NM_CUSTOMDRAW) return std::nullopt;
        const NMCUSTOMDRAW& draw = reinterpret_cast<const NMTBCUSTOMDRAW*>(lParam)->nmcd;
        if (draw.dwDrawStage == CDDS_PREPAINT) return HasFocus() ? CDRF_NOTIFYITEMDRAW : CDRF_DODEFAULT;
        if (draw.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYPOSTPAINT;
        // キーボードで選んでいるボタンは、標準の色の変化が淡いので、太い枠で示す。
        if (draw.dwDrawStage == CDDS_ITEMPOSTPAINT && (draw.uItemState & CDIS_HOT))
            DrawFrame(draw.hdc, draw.rc, ScaleForDpi(kFocusFrameWidth, GetDpiForWindow(hwnd_)), HighContrast() ? GetSysColor(COLOR_HIGHLIGHT) : kFocusOnLight);
        return CDRF_DODEFAULT;
    }
    case WM_COMMAND: return SendMessageW(GetParent(hwnd_), message, wParam, lParam);
    default: return std::nullopt;
    }
}

} // namespace iv
