#include "ui/folder_tiles.h"

#include "ui/resource.h"
#include "ui/theme.h"

#include <windowsx.h>

#include <algorithm>

namespace iv {

namespace {

constexpr UINT kViewMessage = WM_APP + 1; // 描画の途中で見つけた変化を、後で知らせる
constexpr UINT_PTR kScrollTimer = 1;
constexpr UINT kScrollIntervalMs = 100;
constexpr int kScrollEdge = 40; // 96 DPI 基準。並べ替え中に、上下の端からこの範囲で自動スクロールする
constexpr int kMarkWidth = 4;
constexpr int kButtonWidth = 96, kButtonHeight = 28, kBadgeSize = 24;

struct Palette {
    COLORREF background, tile, text, selected, selectedText, inactive, mark, button, buttonText;
};

Palette CurrentPalette()
{
    if (HighContrast()) {
        const COLORREF window = GetSysColor(COLOR_WINDOW), highlight = GetSysColor(COLOR_HIGHLIGHT);
        return {window, window, GetSysColor(COLOR_WINDOWTEXT), highlight, GetSysColor(COLOR_HIGHLIGHTTEXT), highlight, highlight,
                GetSysColor(COLOR_BTNFACE), GetSysColor(COLOR_BTNTEXT)};
    }
    return {kDarkBackground, RGB(48, 48, 48), kDarkText, RGB(0, 95, 184), RGB(255, 255, 255), RGB(80, 80, 80), RGB(255, 200, 0), RGB(225, 225, 225), RGB(0, 0, 0)};
}

void Fill(HDC dc, const RECT& r, COLORREF color)
{
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void DrawPicture(HDC dc, const RECT& area, const Image& image)
{
    // 大きさを変えた直後は、作り直すまで今ある画像を合わせて描く。
    const Size room{static_cast<uint32_t>(area.right - area.left), static_cast<uint32_t>(area.bottom - area.top)};
    const Rect place = Center(Fit(image.size, room), room);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof info.bmiHeader, static_cast<LONG>(image.size.width), -static_cast<LONG>(image.size.height), 1, 32, BI_RGB};
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, area.left + place.left, area.top + place.top, place.right - place.left, place.bottom - place.top, 0, 0,
                  static_cast<int>(image.size.width), static_cast<int>(image.size.height), image.pixels.get(), &info, DIB_RGB_COLORS, SRCCOPY);
}

} // namespace

FolderTiles::FolderTiles(HWND parent, Handler handler) : handler_(std::move(handler))
{
    Create(L"ImageViewerTiles", L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, WS_EX_CONTROLPARENT, parent, 0, 0);
    list_ = CreateWindowExW(0, WC_LISTVIEWW, LoadText(IDS_FOLDER_LIST).c_str(),
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_ICON | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_AUTOARRANGE |
                                LVS_NOLABELWRAP, // 名前の長さで1件の高さが変わらないようにする
                            0, 0, 0, 0, hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!list_) {
        LogFailure("CreateWindowExW(list)", GetLastError());
        throw std::runtime_error("list");
    }
    ListView_SetExtendedListViewStyle(list_, LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
    Rebuild();
}

void FolderTiles::Rebuild()
{
    const UINT dpi = GetDpiForWindow(hwnd_);
    NONCLIENTMETRICSW metrics{sizeof metrics};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi);
    UniqueFont font(CreateFontIndirectW(&metrics.lfMessageFont));
    SendMessageW(list_, WM_SETFONT, reinterpret_cast<WPARAM>(font.Get()), FALSE);
    font_ = std::move(font);
    ListView_SetBkColor(list_, CurrentPalette().background);
    Layout();
}

void FolderTiles::Layout()
{
    RECT client{};
    GetClientRect(hwnd_, &client);
    if (client.right == 0 || client.bottom == 0) return;
    const UINT dpi = GetDpiForWindow(hwnd_);
    const size_t selected = Selected();
    const TileLayout next = LayOutTiles({static_cast<uint32_t>(client.right), static_cast<uint32_t>(client.bottom)},
                                        static_cast<uint32_t>(GetSystemMetricsForDpi(SM_CXVSCROLL, dpi)), dpi);
    SetWindowPos(list_, nullptr, 0, 0, client.right, client.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
    if (next.cell != layout_.cell || next.picture != layout_.picture) {
        layout_ = next;
        SetSpacing(static_cast<int>(next.picture.height));
        FillCells();
        if (selected < count_) ListView_EnsureVisible(list_, static_cast<int>(selected), FALSE);
    }
    InvalidateRect(list_, nullptr, FALSE);
}

// リストに、1件の大きさを伝える。iconHeight は、リストが考える画像の高さ
void FolderTiles::SetSpacing(int iconHeight)
{
    UniqueImageList spacing(ImageList_Create(static_cast<int>(layout_.picture.width), iconHeight, ILC_COLOR32, 0, 1));
    if (!spacing) {
        LogFailure("ImageList_Create", GetLastError());
        return;
    }
    ListView_SetImageList(list_, spacing.Get(), LVSIL_NORMAL);
    spacing_ = std::move(spacing);
    iconHeight_ = iconHeight;
    ListView_SetIconSpacing(list_, static_cast<int>(layout_.cell.width), static_cast<int>(layout_.cell.height));
    ListView_Arrange(list_, LVA_DEFAULT);
}

// リストは画像と1行の文字の高さでスクロールの範囲を決めるので、マスの下端まで届くように画像の高さを合わせる。
void FolderTiles::FillCells()
{
    RECT icon{}, bounds{};
    if (count_ == 0 || !ListView_GetItemRect(list_, 0, &icon, LVIR_ICON) || !ListView_GetItemRect(list_, 0, &bounds, LVIR_BOUNDS)) return;
    const int missing = static_cast<int>(layout_.cell.height) - (bounds.bottom - icon.top);
    if (missing != 0 && iconHeight_ + missing > 0) SetSpacing(iconHeight_ + missing);
}

void FolderTiles::Reset(size_t count, size_t selected)
{
    CancelDrag();
    count_ = std::min<size_t>(count, INT_MAX);
    ListView_SetItemCountEx(list_, static_cast<int>(count_), 0);
    FillCells();
    if (count_ > 0) Select(std::min(selected, count_ - 1));
    InvalidateRect(list_, nullptr, FALSE);
}

void FolderTiles::Redraw(size_t index)
{
    if (index < count_) ListView_RedrawItems(list_, static_cast<int>(index), static_cast<int>(index));
}

size_t FolderTiles::Selected() const
{
    int index = ListView_GetNextItem(list_, -1, LVNI_SELECTED);
    if (index < 0) index = ListView_GetNextItem(list_, -1, LVNI_FOCUSED); // 余白を押して、選択が外れたとき
    return index < 0 ? 0 : static_cast<size_t>(index);
}

void FolderTiles::Select(size_t index)
{
    constexpr UINT kState = LVIS_FOCUSED | LVIS_SELECTED;
    const int item = static_cast<int>(index);
    ListView_SetItemState(list_, -1, 0, LVIS_SELECTED);
    ListView_SetItemState(list_, item, kState, kState);
    ListView_SetSelectionMark(list_, item);
    ListView_EnsureVisible(list_, item, FALSE);
}

POINT FolderTiles::Origin() const
{
    RECT icon{};
    if (count_ == 0 || !ListView_GetItemRect(list_, 0, &icon, LVIR_ICON)) return {};
    return {(icon.left + icon.right - static_cast<LONG>(layout_.cell.width)) / 2, icon.top};
}

RECT FolderTiles::CellRect(size_t index) const
{
    // LVIR_BOUNDS は文字の長さで変わるので、アイコンの位置から一定の大きさを作る。
    RECT icon{};
    ListView_GetItemRect(list_, static_cast<int>(index), &icon, LVIR_ICON);
    const LONG width = static_cast<LONG>(layout_.cell.width), left = (icon.left + icon.right - width) / 2;
    return {left, icon.top, left + width, icon.top + static_cast<LONG>(layout_.cell.height)};
}

RECT FolderTiles::ButtonRect(size_t index) const
{
    const UINT dpi = GetDpiForWindow(hwnd_);
    const LONG width = ScaleForDpi(kButtonWidth, dpi), height = ScaleForDpi(kButtonHeight, dpi);
    if (static_cast<LONG>(layout_.picture.height) < 2 * height || static_cast<LONG>(layout_.picture.width) < width) return {};
    const RECT cell = CellRect(index);
    const LONG left = (cell.left + cell.right - width) / 2, bottom = cell.top + layout_.margin + static_cast<LONG>(layout_.picture.height);
    return {left, bottom - height, left + width, bottom};
}

ListPosition FolderTiles::Visible() const
{
    if (count_ == 0 || layout_.cell.height == 0) return {};
    RECT client{};
    GetClientRect(list_, &client);
    const LONG height = static_cast<LONG>(layout_.cell.height), top = std::max(0L, -Origin().y);
    // 割り切れずに余った数ピクセルは、行と見なさない。
    const LONG bottom = std::max(top, top + client.bottom - 1 - static_cast<LONG>(TileLayout::kRows));
    const size_t first = std::min(static_cast<size_t>(top / height) * layout_.columns, count_ - 1);
    const size_t end = std::min(static_cast<size_t>(bottom / height + 1) * layout_.columns, count_);
    return {first, end > first ? end - first : 0, Selected()};
}

std::optional<LRESULT> FolderTiles::OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (!list_) return std::nullopt;
    switch (message) {
    case WM_SIZE: Layout(); return 0;
    case WM_ERASEBKGND: return 1; // リストが全体を覆う
    case WM_SETFOCUS: TakeFocus(); return 0;
    case WM_NOTIFY: {
        const auto& header = *reinterpret_cast<const NMHDR*>(lParam);
        return header.hwndFrom == list_ ? OnNotify(header, lParam) : std::nullopt;
    }
    case WM_MOUSEMOVE:
        if (dragging_) DragTo({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        return 0;
    case WM_LBUTTONUP: {
        RECT client{};
        GetClientRect(hwnd_, &client);
        EndDrag(PtInRect(&client, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}) != FALSE); // 外で離したら取り消す
        return 0;
    }
    case WM_CAPTURECHANGED: EndDrag(false); return 0;
    case WM_TIMER:
        if (wParam == kScrollTimer) AutoScroll();
        return 0;
    case kViewMessage:
        reportPending_ = false;
        reported_ = Visible();
        handler_.viewChanged();
        return 0;
    default: return std::nullopt;
    }
}

std::optional<LRESULT> FolderTiles::OnNotify(const NMHDR& header, LPARAM lParam)
{
    const auto valid = [this](int index) { return index >= 0 && static_cast<size_t>(index) < count_; };
    switch (header.code) {
    case LVN_GETDISPINFOW: {
        LVITEMW& item = reinterpret_cast<NMLVDISPINFOW*>(lParam)->item;
        if (!(item.mask & LVIF_TEXT) || item.cchTextMax <= 0) return 0;
        std::wstring text;
        if (valid(item.iItem)) {
            const Tile tile = handler_.tile(static_cast<size_t>(item.iItem));
            text = tile.message.empty() ? tile.name : tile.name + L" (" + tile.message + L")"; // 読み上げで状態も伝える
        }
        wcsncpy_s(item.pszText, static_cast<size_t>(item.cchTextMax), text.c_str(), _TRUNCATE);
        return 0;
    }
    case LVN_GETINFOTIPW: {
        auto& tip = *reinterpret_cast<NMLVGETINFOTIPW*>(lParam);
        if (valid(tip.iItem) && tip.cchTextMax > 0)
            wcsncpy_s(tip.pszText, static_cast<size_t>(tip.cchTextMax), handler_.tip(static_cast<size_t>(tip.iItem)).c_str(), _TRUNCATE);
        return 0;
    }
    case NM_CUSTOMDRAW: return OnDraw(*reinterpret_cast<const NMLVCUSTOMDRAW*>(lParam));
    case LVN_BEGINDRAG:
        if (const int index = reinterpret_cast<const NMLISTVIEW*>(lParam)->iItem; valid(index)) BeginDrag(static_cast<size_t>(index));
        return 0;
    case NM_CLICK: {
        const POINT at = reinterpret_cast<const NMITEMACTIVATE*>(lParam)->ptAction;
        const ListPosition visible = Visible();
        for (size_t i = visible.first; i < visible.first + visible.count; ++i) {
            const RECT button = ButtonRect(i);
            if (!PtInRect(&button, at)) continue;
            if (!handler_.tile(i).action.empty()) handler_.action(i);
            break;
        }
        return 0;
    }
    case LVN_ITEMACTIVATE: // ダブルクリックか Enter
        if (const int index = reinterpret_cast<const NMITEMACTIVATE*>(lParam)->iItem; valid(index)) handler_.open(static_cast<size_t>(index));
        return 0;
    case LVN_KEYDOWN:
        if (reinterpret_cast<const NMLVKEYDOWN*>(lParam)->wVKey == VK_DELETE && count_ > 0 && !dragging_) handler_.remove(Selected());
        return 0;
    default: return std::nullopt;
    }
}

LRESULT FolderTiles::OnDraw(const NMLVCUSTOMDRAW& draw)
{
    switch (draw.nmcd.dwDrawStage) {
    case CDDS_PREPAINT: {
        const ListPosition now = Visible();
        if ((now.first != reported_.first || now.count != reported_.count || now.selected != reported_.selected) && !reportPending_)
            reportPending_ = PostMessageW(hwnd_, kViewMessage, 0, 0) != FALSE;
        return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
    }
    case CDDS_ITEMPREPAINT:
        if (draw.nmcd.dwItemSpec < count_) DrawTile(draw.nmcd.hdc, draw.nmcd.dwItemSpec);
        return CDRF_SKIPDEFAULT;
    case CDDS_POSTPAINT:
        DrawInsertionMark(draw.nmcd.hdc);
        if (observer_) observer_();
        return CDRF_DODEFAULT;
    default: return CDRF_DODEFAULT;
    }
}

void FolderTiles::DrawTile(HDC dc, size_t index)
{
    const Palette palette = CurrentPalette();
    const Tile tile = handler_.tile(index);
    const RECT cell = CellRect(index);
    const int margin = layout_.margin, gap = margin / 2;
    const RECT box{cell.left + gap, cell.top + gap, cell.right - gap, cell.bottom - gap};
    const bool selected = (ListView_GetItemState(list_, static_cast<int>(index), LVIS_SELECTED) & LVIS_SELECTED) != 0;
    const bool active = GetFocus() == list_;
    Fill(dc, box, !selected ? palette.tile : active ? palette.selected : palette.inactive);

    const RECT area{cell.left + margin, cell.top + margin, cell.left + margin + static_cast<LONG>(layout_.picture.width),
                    cell.top + margin + static_cast<LONG>(layout_.picture.height)};
    const HGDIOBJ previous = SelectObject(dc, font_.Get());
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, selected ? palette.selectedText : palette.text);
    const RECT button = tile.action.empty() ? RECT{} : ButtonRect(index);
    if (tile.picture) {
        DrawPicture(dc, area, *tile.picture);
        if (!tile.message.empty()) { // 前の内容を表示している
            const std::wstring& mark = tile.badge;
            const int size = ScaleForDpi(kBadgeSize, GetDpiForWindow(hwnd_));
            SIZE text{};
            GetTextExtentPoint32W(dc, mark.c_str(), static_cast<int>(mark.size()), &text);
            RECT badge{area.right - std::max<LONG>(size, text.cx + size / 2), area.top, area.right, area.top + size};
            Fill(dc, badge, palette.button);
            SetTextColor(dc, palette.buttonText);
            DrawTextW(dc, mark.c_str(), -1, &badge, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SetTextColor(dc, selected ? palette.selectedText : palette.text);
        }
    } else if (!tile.message.empty()) {
        // 複数行の文字は、高さを測ってから上下の中央に置く。
        RECT room = area;
        if (!IsRectEmpty(&button)) room.bottom = button.top - margin / 2;
        RECT text = room;
        DrawTextW(dc, tile.message.c_str(), -1, &text, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        RECT place = room;
        place.top += std::max(0L, (room.bottom - room.top - (text.bottom - text.top)) / 2);
        DrawTextW(dc, tile.message.c_str(), -1, &place, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    if (!IsRectEmpty(&button)) {
        RECT face = button;
        Fill(dc, face, palette.button);
        SetTextColor(dc, palette.buttonText);
        DrawTextW(dc, tile.action.c_str(), -1, &face, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SetTextColor(dc, selected ? palette.selectedText : palette.text);
    }
    RECT caption{area.left, area.bottom, area.right, area.bottom + layout_.caption};
    DrawTextW(dc, tile.name.c_str(), -1, &caption, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, previous);
}

void FolderTiles::DrawInsertionMark(HDC dc) const
{
    if (!insertion_ || count_ == 0) return;
    const bool atEnd = *insertion_ >= count_;
    const RECT cell = CellRect(atEnd ? count_ - 1 : *insertion_);
    const int half = ScaleForDpi(kMarkWidth, GetDpiForWindow(hwnd_)) / 2;
    const LONG x = atEnd ? cell.right : std::max<LONG>(cell.left, half);
    Fill(dc, {x - half, cell.top, x + half, cell.bottom}, CurrentPalette().mark);
}

void FolderTiles::BeginDrag(size_t index)
{
    if (!handler_.canMove()) return;
    dragging_ = index;
    insertion_.reset();
    SetCapture(hwnd_);
    SetTimer(hwnd_, kScrollTimer, kScrollIntervalMs, nullptr);
}

void FolderTiles::DragTo(POINT at)
{
    RECT client{};
    GetClientRect(hwnd_, &client);
    const POINT origin = Origin();
    std::optional<size_t> next;
    if (PtInRect(&client, at)) next = InsertionIndex(layout_, at.x - origin.x, at.y - origin.y, count_);
    if (next == insertion_) return;
    insertion_ = next;
    InvalidateRect(list_, nullptr, FALSE);
}

void FolderTiles::AutoScroll()
{
    if (!dragging_) return;
    POINT at{};
    RECT client{};
    GetCursorPos(&at);
    ScreenToClient(hwnd_, &at);
    GetClientRect(hwnd_, &client);
    if (!PtInRect(&client, at)) return;
    const int edge = ScaleForDpi(kScrollEdge, GetDpiForWindow(hwnd_)), step = static_cast<int>(layout_.cell.height / 4);
    if (at.y < edge) ListView_Scroll(list_, 0, -step);
    else if (at.y >= client.bottom - edge) ListView_Scroll(list_, 0, step);
    else return;
    DragTo(at);
}

void FolderTiles::EndDrag(bool commit)
{
    if (!dragging_) return;
    const size_t from = *dragging_;
    const std::optional<size_t> before = insertion_;
    dragging_.reset(); // ReleaseCapture で再び呼ばれても、何もしない
    insertion_.reset();
    KillTimer(hwnd_, kScrollTimer);
    ReleaseCapture();
    InvalidateRect(list_, nullptr, FALSE);
    if (commit && before && *before != from && *before != from + 1) MoveTile(from, *before);
}

bool FolderTiles::CancelDrag()
{
    if (!dragging_) return false;
    EndDrag(false);
    return true;
}

void FolderTiles::MoveTile(size_t from, size_t before)
{
    Select(handler_.move(from, before));
    InvalidateRect(list_, nullptr, FALSE);
}

void FolderTiles::MoveSelected(WPARAM arrowKey)
{
    if (count_ == 0 || dragging_ || !handler_.canMove()) return;
    const size_t from = Selected(), columns = layout_.columns;
    if (arrowKey == VK_LEFT && from > 0) MoveTile(from, from - 1);
    else if (arrowKey == VK_RIGHT && from + 1 < count_) MoveTile(from, from + 2);
    else if (arrowKey == VK_UP && from >= columns) MoveTile(from, from - columns);
    else if (arrowKey == VK_DOWN && from + 1 < count_) MoveTile(from, std::min(from + columns + 1, count_));
}

} // namespace iv
