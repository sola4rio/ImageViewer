#include "ui/bottom_bar.h"

#include "core/layout.h"
#include "ui/resource.h"

#include <algorithm>
#include <iterator>

namespace iv {

namespace {

// 96 DPI 基準
constexpr int kHeight = 44;
constexpr int kIconSize = 20;
constexpr int kButtonSize = 36;
constexpr int kLabelPadding = 8;

constexpr int kLabelCommand = 1; // ページ番号を置く空き
constexpr wchar_t kGlyphs[] = {0xE838, 0xE76B, 0xE76C, 0xE740, 0xE73F}; // 開く、前へ、次へ、全画面、全画面の解除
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
    toolbar_ = label_ = nullptr;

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

    // ページ番号の幅は、多い枚数でも変わらないように決める。
    SIZE widest{};
    {
        const UniqueMemoryDc dc(CreateCompatibleDC(nullptr));
        const SelectScope select(dc.Get(), font_.Get());
        constexpr wchar_t kWidest[] = L"000000/000000";
        GetTextExtentPoint32W(dc.Get(), kWidest, static_cast<int>(std::size(kWidest)) - 1, &widest);
    }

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
    const std::wstring open = LoadText(IDS_OPEN), previous = LoadText(IDS_PREVIOUS), next = LoadText(IDS_NEXT),
                       full = LoadText(fullscreen_ ? IDS_EXIT_FULLSCREEN : IDS_FULLSCREEN);
    const int gap = ScaleForDpi(kLabelPadding, dpi);
    const TBBUTTON buttons[] = {
        button(0, IDC_OPEN, open),
        space(gap, 0),
        button(1, IDC_PREVIOUS, previous),
        space(widest.cx + 2 * gap, kLabelCommand),
        button(2, IDC_NEXT, next),
        space(gap, 0),
        button(fullscreen_ ? kExitFullscreenIcon : 3, IDC_FULLSCREEN, full),
    };
    SendMessageW(toolbar_, TB_ADDBUTTONSW, std::size(buttons), reinterpret_cast<LPARAM>(buttons));

    label_ = CreateWindowExW(0, WC_STATICW, page_.c_str(), WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX, 0, 0, 0,
                             0, toolbar_, nullptr, instance, nullptr);
    if (label_) SendMessageW(label_, WM_SETFONT, reinterpret_cast<WPARAM>(font_.Get()), FALSE);
    SendMessageW(toolbar_, TB_ENABLEBUTTON, IDC_PREVIOUS, canMoveBack_);
    SendMessageW(toolbar_, TB_ENABLEBUTTON, IDC_NEXT, canMoveForward_);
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
    RECT place{};
    if (label_ && SendMessageW(toolbar_, TB_GETRECT, kLabelCommand, reinterpret_cast<LPARAM>(&place)))
        SetWindowPos(label_, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
}

void BottomBar::SetPage(size_t index, size_t count)
{
    const std::wstring page = count == 0 ? std::wstring() : std::to_wstring(index + 1) + L"/" + std::to_wstring(count);
    if (page != page_) {
        page_ = page;
        SetWindowTextW(label_, page_.c_str());
    }
    const bool back = index > 0, forward = index + 1 < count;
    if (back != canMoveBack_) SendMessageW(toolbar_, TB_ENABLEBUTTON, IDC_PREVIOUS, back);
    if (forward != canMoveForward_) SendMessageW(toolbar_, TB_ENABLEBUTTON, IDC_NEXT, forward);
    canMoveBack_ = back;
    canMoveForward_ = forward;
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
    case WM_SIZE: Center(); return 0;
    case WM_ERASEBKGND:
    case WM_PRINTCLIENT: { // 後者は、ツールバーが背景を描くときに来る
        RECT client{};
        GetClientRect(hwnd_, &client);
        FillRect(reinterpret_cast<HDC>(wParam), &client, GetSysColorBrush(COLOR_BTNFACE));
        return 1;
    }
    case WM_COMMAND: return SendMessageW(GetParent(hwnd_), message, wParam, lParam);
    default: return std::nullopt;
    }
}

} // namespace iv
