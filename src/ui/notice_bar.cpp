#include "ui/notice_bar.h"

#include "core/layout.h"
#include "ui/resource.h"
#include "ui/theme.h"

#include <algorithm>

namespace iv {

namespace {

// 96 DPI 基準
constexpr int kHeight = 40;
constexpr int kButtonHeight = 28;
constexpr int kButtonPadding = 14;
constexpr int kGap = 8;
constexpr int kFrameWidth = 3, kFrameGap = 2; // 選んでいるボタンの枠。ボタンの周りの余白(6 以上)に収める

struct Button {
    int command;
    UINT text;
};
constexpr Button kButtons[] = {{IDC_RELOAD, IDS_RELOAD}, {IDC_SIGN_IN, IDS_SIGN_IN}, {IDC_CANCEL_LOADING, IDS_CANCEL_LOADING}};

} // namespace

NoticeBar::NoticeBar(HWND parent)
{
    Create(L"ImageViewerNotice", L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, WS_EX_CONTROLPARENT, parent, 0, 0);
    const auto child = [this](const wchar_t* type, const std::wstring& text, DWORD style, int command) {
        const HWND window = CreateWindowExW(0, type, text.c_str(), WS_CHILD | style, 0, 0, 0, 0, hwnd_,
                                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(command)), GetModuleHandleW(nullptr), nullptr);
        if (!window) {
            LogFailure("CreateWindowExW(notice)", GetLastError());
            throw std::runtime_error("notice");
        }
        return window;
    };
    label_ = child(L"STATIC", {}, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, 0);
    for (const Button& button : kButtons) buttons_.push_back(child(L"BUTTON", LoadText(button.text), WS_TABSTOP | BS_PUSHBUTTON | BS_NOTIFY, button.command));
    Rebuild();
}

void NoticeBar::Rebuild()
{
    NONCLIENTMETRICSW metrics{sizeof metrics};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, GetDpiForWindow(hwnd_));
    UniqueFont font(CreateFontIndirectW(&metrics.lfMessageFont));
    SendMessageW(label_, WM_SETFONT, reinterpret_cast<WPARAM>(font.Get()), FALSE);
    for (const HWND button : buttons_) SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font.Get()), FALSE);
    font_ = std::move(font);
    Arrange();
    InvalidateRect(hwnd_, nullptr, TRUE);
}

bool NoticeBar::Show(Content content)
{
    if (content == content_) return false;
    content_ = std::move(content);
    SetWindowTextW(label_, content_.text.c_str());
    EnableWindow(GetDlgItem(hwnd_, IDC_SIGN_IN), content_.signInEnabled);
    Arrange();
    InvalidateRect(hwnd_, nullptr, TRUE);
    return true;
}

int NoticeBar::WidthOf(const std::wstring& text) const
{
    const UniqueMemoryDc dc(CreateCompatibleDC(nullptr));
    const HGDIOBJ previous = SelectObject(dc.Get(), font_.Get());
    SIZE size{};
    GetTextExtentPoint32W(dc.Get(), text.c_str(), static_cast<int>(text.size()), &size);
    SelectObject(dc.Get(), previous);
    return static_cast<int>(size.cx);
}

SIZE NoticeBar::Measure() const
{
    const UINT dpi = GetDpiForWindow(hwnd_);
    const int gap = ScaleForDpi(kGap, dpi);
    int width = gap;
    for (const Button& button : kButtons)
        if (std::ranges::find(content_.commands, button.command) != content_.commands.end())
            width += WidthOf(LoadText(button.text)) + 2 * ScaleForDpi(kButtonPadding, dpi) + gap;
    return {width, ScaleForDpi(kHeight, dpi)};
}

void NoticeBar::Arrange()
{
    RECT client{};
    GetClientRect(hwnd_, &client);
    const UINT dpi = GetDpiForWindow(hwnd_);
    const int gap = ScaleForDpi(kGap, dpi), height = ScaleForDpi(kButtonHeight, dpi), top = (client.bottom - height) / 2;
    const int buttons = static_cast<int>(Measure().cx) - gap;
    const int text = content_.text.empty() ? 0 : WidthOf(content_.text) + gap;
    // 文とボタンをまとめて中央に置く。収まらなければ、文を省略する。
    const int room = std::max(0, static_cast<int>(client.right) - buttons - 2 * gap), shown = std::min(text, room);
    int x = std::max(gap, (static_cast<int>(client.right) - shown - buttons) / 2);
    SetWindowPos(label_, nullptr, x, top, shown, height, SWP_NOZORDER | SWP_NOACTIVATE | (shown > 0 ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    x += shown + (shown > 0 ? gap : 0);
    for (size_t i = 0; i < buttons_.size(); ++i) {
        const bool visible = std::ranges::find(content_.commands, kButtons[i].command) != content_.commands.end();
        const int width = visible ? WidthOf(LoadText(kButtons[i].text)) + 2 * ScaleForDpi(kButtonPadding, dpi) : 0;
        SetWindowPos(buttons_[i], nullptr, x, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
        if (visible) x += width + gap;
    }
}

bool NoticeBar::FocusNext()
{
    const HWND focus = GetFocus();
    const auto current = std::ranges::find(buttons_, focus);
    for (auto it = current == buttons_.end() ? buttons_.begin() : current + 1; it != buttons_.end(); ++it) {
        if ((GetWindowLongW(*it, GWL_STYLE) & WS_VISIBLE) == 0 || !IsWindowEnabled(*it)) continue;
        SetFocus(*it);
        return true;
    }
    return false;
}

void NoticeBar::PressFocused()
{
    if (HasFocus()) SendMessageW(GetFocus(), BM_CLICK, 0, 0);
}

COLORREF NoticeBar::Background() const
{
    if (!content_.centered) return GetSysColor(COLOR_BTNFACE);
    return HighContrast() ? GetSysColor(COLOR_WINDOW) : kDarkBackground;
}

// 標準のボタンは、選ばれたときの色の変化が淡くて見分けにくいので、外側に太い枠を描く。
void NoticeBar::DrawFocusFrame(HDC dc) const
{
    const HWND focus = GetFocus();
    if (std::ranges::find(buttons_, focus) == buttons_.end() || (GetWindowLongW(focus, GWL_STYLE) & WS_VISIBLE) == 0) return;
    RECT frame{};
    GetWindowRect(focus, &frame);
    MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&frame), 2);
    const UINT dpi = GetDpiForWindow(hwnd_);
    const int gap = ScaleForDpi(kFrameGap, dpi), width = ScaleForDpi(kFrameWidth, dpi);
    InflateRect(&frame, gap, gap);
    const RECT inner = frame;
    InflateRect(&frame, width, width);
    SetDCBrushColor(dc, HighContrast() ? GetSysColor(COLOR_HIGHLIGHT) : content_.centered ? kFocusOnDark : kFocusOnLight);
    const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    for (const RECT& side : {RECT{frame.left, frame.top, frame.right, inner.top}, RECT{frame.left, inner.bottom, frame.right, frame.bottom},
                             RECT{frame.left, inner.top, inner.left, inner.bottom}, RECT{inner.right, inner.top, frame.right, inner.bottom}})
        FillRect(dc, &side, brush);
}

std::optional<LRESULT> NoticeBar::OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (!label_) return std::nullopt;
    const auto dc = reinterpret_cast<HDC>(wParam);
    switch (message) {
    case WM_SIZE:
        Arrange();
        InvalidateRect(hwnd_, nullptr, TRUE); // ボタンと一緒に、枠の位置も変わる
        return 0;
    case WM_ERASEBKGND: {
        RECT client{};
        GetClientRect(hwnd_, &client);
        SetDCBrushColor(dc, Background());
        FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        DrawFocusFrame(dc);
        return 1;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
        SetBkColor(dc, Background());
        SetDCBrushColor(dc, Background());
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    case WM_COMMAND:
        if (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS) InvalidateRect(hwnd_, nullptr, TRUE);
        // 親は通知の種類を見ないので、押されたときだけ伝える。
        return HIWORD(wParam) == BN_CLICKED ? SendMessageW(GetParent(hwnd_), message, wParam, lParam) : 0;
    default: return std::nullopt;
    }
}

} // namespace iv
