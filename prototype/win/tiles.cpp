// 試作D: 標準の仮想リスト(LVS_OWNERDATA)で、一覧モードのタイルを作れるか確かめる。
#include "loader.h"

#include <windowsx.h>

#include <commctrl.h>
#include <uiautomation.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace proto;

namespace {

constexpr UINT_PTR kScrollTimer = 1;
constexpr int kListId = 100;

struct Tile {
    std::wstring name;
    Image image;
    bool error = false;
};

struct GdiDeleter {
    using pointer = HGDIOBJ;
    void operator()(HGDIOBJ h) const { DeleteObject(h); }
};
using UniqueGdi = std::unique_ptr<HGDIOBJ, GdiDeleter>;

struct ImageListDeleter {
    void operator()(HIMAGELIST h) const { ImageList_Destroy(h); }
};
using UniqueImageList = std::unique_ptr<_IMAGELIST, ImageListDeleter>;

class TileWindow {
public:
    TileWindow(std::vector<Tile> tiles, UINT dpiOverride, bool popup) : tiles_(std::move(tiles)), dpiOverride_(dpiOverride)
    {
        INITCOMMONCONTROLSEX init{sizeof init, ICC_LISTVIEW_CLASSES};
        if (!InitCommonControlsEx(&init)) throw std::runtime_error("InitCommonControlsEx");
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"ImageViewerTilesPrototype";
        if (!RegisterClassExW(&wc)) Check(HRESULT_FROM_WIN32(GetLastError()), "RegisterClassExW");
        const DWORD style = popup ? WS_POPUP : WS_OVERLAPPEDWINDOW;
        hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"ImageViewer tiles prototype", style | WS_CLIPCHILDREN, popup ? 0 : CW_USEDEFAULT,
                                popup ? 0 : CW_USEDEFAULT, 1920, 1040, nullptr, nullptr, wc.hInstance, this);
        if (!hwnd_) Check(HRESULT_FROM_WIN32(GetLastError()), "CreateWindowExW");
        list_ = CreateWindowExW(0, WC_LISTVIEWW, L"フォルダー一覧",
                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_ICON | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_AUTOARRANGE,
                                0, 0, 100, 100, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kListId)), wc.hInstance, nullptr);
        if (!list_) Check(HRESULT_FROM_WIN32(GetLastError()), "CreateWindowExW(list)");
        ListView_SetExtendedListViewStyle(list_, LVS_EX_DOUBLEBUFFER);
        ListView_SetBkColor(list_, RGB(32, 32, 32));
        ListView_SetItemCountEx(list_, static_cast<int>(tiles_.size()), 0);
        Layout();
        ListView_SetItemState(list_, 0, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
        ShowWindow(hwnd_, SW_SHOW);
        SetFocus(list_);
    }

    HWND Window() const { return hwnd_; }
    HWND List() const { return list_; }
    const std::vector<Tile>& Tiles() const { return tiles_; }

    int FullyVisible() const
    {
        RECT client{};
        GetClientRect(list_, &client);
        int count = 0;
        for (int i = 0; i < static_cast<int>(tiles_.size()); ++i) {
            RECT r{};
            if (ListView_GetItemRect(list_, i, &r, LVIR_BOUNDS) && r.left >= 0 && r.top >= 0 && r.right <= client.right && r.bottom <= client.bottom)
                ++count;
        }
        return count;
    }

    RECT ButtonRect(int index) const { return ButtonIn(TileRect(index)); }

    // 挿入位置: 点と同じ行で、中央が点より右にある最初のタイルの前。
    int InsertionIndex(POINT pt) const
    {
        const int count = static_cast<int>(tiles_.size());
        int last = -1;
        for (int i = 0; i < count; ++i) {
            const RECT r = TileRect(i);
            if (pt.y < r.top) return last >= 0 ? last + 1 : i;
            if (pt.y >= r.top && pt.y < r.top + cellHeight_) {
                if (pt.x < (r.left + r.right) / 2) return i;
                last = i;
            }
        }
        return count;
    }

private:
    int Scale(int value) const { return MulDiv(value, static_cast<int>(dpiOverride_ ? dpiOverride_ : GetDpiForWindow(hwnd_)), 96); }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_NCCREATE)
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
        auto* self = reinterpret_cast<TileWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            PostQuitMessage(0);
        } else if (self && self->list_) {
            try {
                LRESULT result = 0;
                if (self->Handle(message, wParam, lParam, result)) return result;
            } catch (const std::exception& e) {
                fprintf(stderr, "ui: %s\n", e.what());
                DestroyWindow(hwnd);
                return 0;
            }
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    bool Handle(UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result)
    {
        switch (message) {
        case WM_SIZE: Layout(); return true;
        case WM_SETFOCUS: SetFocus(list_); return true;
        case WM_DPICHANGED: {
            const auto* r = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            Layout();
            return true;
        }
        case WM_NOTIFY: return OnNotify(*reinterpret_cast<NMHDR*>(lParam), lParam, result);
        case WM_MOUSEMOVE:
            if (dragging_ >= 0) MoveDrag({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return true;
        case WM_LBUTTONUP: EndDrag(true); return true;
        case WM_CAPTURECHANGED: EndDrag(false); return true;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) EndDrag(false);
            return true;
        case WM_TIMER:
            if (wParam == kScrollTimer) AutoScroll();
            return true;
        default: return false;
        }
    }

    void Layout()
    {
        RECT client{};
        GetClientRect(hwnd_, &client);
        MoveWindow(list_, 0, 0, client.right, client.bottom, TRUE);
        const int dpi = Scale(96);
        const int scrollBar = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
        cellWidth_ = std::max<int>(Scale(80), (client.right - scrollBar) / 4);
        cellHeight_ = std::max<int>(Scale(80), client.bottom / 4);
        textHeight_ = Scale(28);

        LOGFONTW lf{};
        lf.lfHeight = -Scale(16);
        lf.lfCharSet = DEFAULT_CHARSET;
        wcscpy_s(lf.lfFaceName, L"Yu Gothic UI");
        UniqueGdi font(CreateFontIndirectW(&lf));
        if (!font) throw std::runtime_error("CreateFontIndirectW");
        SendMessageW(list_, WM_SETFONT, reinterpret_cast<WPARAM>(font.get()), FALSE);
        font_ = std::move(font);

        // 画像は自前で描く。イメージリストは、タイルの大きさをリストに伝えるためだけに使う。
        UniqueImageList images(ImageList_Create(cellWidth_ - Scale(16), cellHeight_ - textHeight_ - Scale(16), ILC_COLOR32, 0, 1));
        if (!images) throw std::runtime_error("ImageList_Create");
        ListView_SetImageList(list_, images.get(), LVSIL_NORMAL);
        images_ = std::move(images);
        ListView_SetIconSpacing(list_, cellWidth_, cellHeight_);
        ListView_Arrange(list_, LVA_DEFAULT);
        InvalidateRect(list_, nullptr, FALSE);
    }

    RECT TileRect(int index) const
    {
        // LVIR_BOUNDS は文字の長さで変わるので、アイコンの位置から一定の大きさを作る。
        RECT icon{};
        ListView_GetItemRect(list_, index, &icon, LVIR_ICON);
        const int center = (icon.left + icon.right) / 2;
        const int width = cellWidth_ - Scale(12);
        return {center - width / 2, icon.top, center - width / 2 + width, icon.top + cellHeight_ - Scale(12)};
    }

    RECT ButtonIn(const RECT& tile) const
    {
        const int cx = (tile.left + tile.right) / 2, cy = (tile.top + tile.bottom - textHeight_) / 2;
        return {cx - Scale(60), cy + Scale(8), cx + Scale(60), cy + Scale(40)};
    }

    bool OnNotify(NMHDR& header, LPARAM lParam, LRESULT& result)
    {
        if (header.hwndFrom != list_) return false;
        switch (header.code) {
        case LVN_GETDISPINFOW: {
            auto& item = reinterpret_cast<NMLVDISPINFOW*>(lParam)->item;
            if ((item.mask & LVIF_TEXT) && item.iItem >= 0 && item.iItem < static_cast<int>(tiles_.size()) && item.cchTextMax > 0) {
                const Tile& tile = tiles_[item.iItem];
                // 読み上げにも使われるので、状態も文字に含める。
                const std::wstring text = tile.error ? tile.name + L" (読み込みエラー、F5 で再読み込み)" : tile.name;
                wcsncpy_s(item.pszText, item.cchTextMax, text.c_str(), _TRUNCATE);
            }
            return true;
        }
        case NM_CUSTOMDRAW: result = OnDraw(*reinterpret_cast<NMLVCUSTOMDRAW*>(lParam)); return true;
        case LVN_BEGINDRAG:
            dragging_ = reinterpret_cast<NMLISTVIEW*>(lParam)->iItem;
            SetCapture(hwnd_);
            SetTimer(hwnd_, kScrollTimer, 100, nullptr);
            return true;
        case NM_CLICK: {
            const auto& click = *reinterpret_cast<NMITEMACTIVATE*>(lParam);
            for (int i = 0; i < static_cast<int>(tiles_.size()); ++i) {
                const RECT button = ButtonRect(i);
                if (tiles_[i].error && PtInRect(&button, click.ptAction)) Retry(i);
            }
            return true;
        }
        case LVN_KEYDOWN:
            if (reinterpret_cast<NMLVKEYDOWN*>(lParam)->wVKey == VK_F5) Retry(ListView_GetNextItem(list_, -1, LVNI_FOCUSED));
            return true;
        default: return false;
        }
    }

    void Retry(int index)
    {
        if (index < 0) return;
        tiles_[index].error = false;
        ListView_RedrawItems(list_, index, index);
    }

    LRESULT OnDraw(NMLVCUSTOMDRAW& draw)
    {
        switch (draw.nmcd.dwDrawStage) {
        case CDDS_PREPAINT: return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
        case CDDS_ITEMPREPAINT: DrawTile(draw.nmcd.hdc, static_cast<int>(draw.nmcd.dwItemSpec)); return CDRF_SKIPDEFAULT;
        case CDDS_POSTPAINT: DrawInsertionMark(draw.nmcd.hdc); return CDRF_DODEFAULT;
        default: return CDRF_DODEFAULT;
        }
    }

    void DrawTile(HDC dc, int index)
    {
        if (index < 0 || index >= static_cast<int>(tiles_.size())) return;
        const Tile& tile = tiles_[index];
        const RECT r = TileRect(index);
        const bool selected = (ListView_GetItemState(list_, index, LVIS_SELECTED) & LVIS_SELECTED) != 0;
        const auto fill = [dc](const RECT& rect, COLORREF color) { SetDCBrushColor(dc, color); FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH))); };
        fill(r, selected ? RGB(0, 95, 184) : RGB(48, 48, 48));

        const int pad = Scale(6);
        const RECT area{r.left + pad, r.top + pad, r.right - pad, r.bottom - textHeight_};
        const HGDIOBJ oldFont = SelectObject(dc, font_.get());
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        if (tile.error) {
            RECT message = area;
            message.bottom = ButtonIn(r).top;
            DrawTextW(dc, L"保存場所に接続できません", -1, &message, DT_CENTER | DT_BOTTOM | DT_SINGLELINE | DT_END_ELLIPSIS);
            RECT button = ButtonIn(r);
            fill(button, RGB(90, 90, 90));
            DrawTextW(dc, L"再読み込み", -1, &button, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (tile.image.width > 0) {
            const double scale = std::min(double(area.right - area.left) / tile.image.width, double(area.bottom - area.top) / tile.image.height);
            const int w = static_cast<int>(tile.image.width * scale), h = static_cast<int>(tile.image.height * scale);
            BITMAPINFO info{};
            info.bmiHeader = {sizeof info.bmiHeader, static_cast<LONG>(tile.image.width), -static_cast<LONG>(tile.image.height), 1, 32, BI_RGB, 0, 0, 0, 0, 0};
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            StretchDIBits(dc, area.left + (area.right - area.left - w) / 2, area.top + (area.bottom - area.top - h) / 2, w, h, 0, 0,
                          tile.image.width, tile.image.height, tile.image.pixels.get(), &info, DIB_RGB_COLORS, SRCCOPY);
        }
        RECT label{r.left + pad, r.bottom - textHeight_, r.right - pad, r.bottom};
        DrawTextW(dc, tile.name.c_str(), -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, oldFont);
    }

    void DrawInsertionMark(HDC dc)
    {
        if (dragging_ < 0 || insertion_ < 0 || tiles_.empty()) return;
        const bool atEnd = insertion_ >= static_cast<int>(tiles_.size());
        const RECT r = TileRect(atEnd ? insertion_ - 1 : insertion_);
        const int x = atEnd ? r.right + Scale(4) : r.left - Scale(8);
        const RECT mark{x, r.top, x + Scale(4), r.bottom};
        SetDCBrushColor(dc, RGB(255, 200, 0));
        FillRect(dc, &mark, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    void MoveDrag(POINT pt)
    {
        const int next = InsertionIndex(pt);
        if (next == insertion_) return;
        insertion_ = next;
        InvalidateRect(list_, nullptr, FALSE);
    }

    void AutoScroll()
    {
        POINT pt{};
        RECT client{};
        GetCursorPos(&pt);
        ScreenToClient(hwnd_, &pt);
        GetClientRect(hwnd_, &client);
        const int edge = Scale(40);
        if (pt.y < edge) ListView_Scroll(list_, 0, -cellHeight_ / 4);
        else if (pt.y > client.bottom - edge) ListView_Scroll(list_, 0, cellHeight_ / 4);
    }

    void EndDrag(bool commit)
    {
        if (dragging_ < 0) return;
        const int from = dragging_, to = insertion_;
        dragging_ = insertion_ = -1; // ReleaseCapture で再び呼ばれても、何もしない
        KillTimer(hwnd_, kScrollTimer);
        ReleaseCapture();
        if (commit && to >= 0 && to != from && to != from + 1) {
            const auto begin = tiles_.begin();
            if (to > from) std::rotate(begin + from, begin + from + 1, begin + to);
            else std::rotate(begin + to, begin + from, begin + from + 1);
            const int landed = to > from ? to - 1 : to;
            ListView_SetItemState(list_, landed, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
        }
        InvalidateRect(list_, nullptr, FALSE);
    }

    std::vector<Tile> tiles_;
    const UINT dpiOverride_;
    HWND hwnd_ = nullptr;
    HWND list_ = nullptr;
    int cellWidth_ = 0, cellHeight_ = 0, textHeight_ = 0;
    int dragging_ = -1, insertion_ = -1;
    UniqueGdi font_;
    UniqueImageList images_;
};

void SaveScreenshot(HWND hwnd, Decoder& decoder, const std::wstring& path)
{
    RECT r{};
    GetClientRect(hwnd, &r);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof info.bmiHeader, r.right, -r.bottom, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits = nullptr;
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) throw std::runtime_error("CreateCompatibleDC");
    UniqueGdi bitmap(CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!bitmap) { DeleteDC(dc); throw std::bad_alloc(); }
    const HGDIOBJ old = SelectObject(dc, bitmap.get());
    const BOOL printed = PrintWindow(hwnd, dc, PW_CLIENTONLY | PW_RENDERFULLCONTENT);
    GdiFlush();
    SelectObject(dc, old);
    DeleteDC(dc);
    if (!printed) throw std::runtime_error("PrintWindow");

    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    Check(decoder.Factory()->CreateStream(&stream), "CreateStream");
    Check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "InitializeFromFilename");
    Check(decoder.Factory()->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "CreateEncoder");
    Check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Initialize");
    Check(encoder->CreateNewFrame(&frame, nullptr), "CreateNewFrame");
    Check(frame->Initialize(nullptr), "Initialize");
    Check(frame->SetSize(r.right, r.bottom), "SetSize");
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGR;
    Check(frame->SetPixelFormat(&format), "SetPixelFormat");
    ComPtr<IWICBitmap> source;
    Check(decoder.Factory()->CreateBitmapFromMemory(r.right, r.bottom, GUID_WICPixelFormat32bppBGR, r.right * 4, r.right * 4 * r.bottom,
                                                    static_cast<BYTE*>(bits), &source), "CreateBitmapFromMemory");
    Check(frame->WriteSource(source.Get(), nullptr), "WriteSource");
    Check(frame->Commit(), "Commit");
    Check(encoder->Commit(), "Commit");
}

struct AccessibleItems { int count = 0; std::wstring first; bool reloadButton = false; };

// 読み上げソフトと同じ経路で、一覧の中身がどう見えるかを調べる。
AccessibleItems ReadAccessibleItems(HWND list)
{
    AccessibleItems result;
    const DWORD uiThread = GetCurrentThreadId();
    std::thread client([&] {
        try {
            ComInit com;
            ComPtr<IUIAutomation> automation;
            Check(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)), "CUIAutomation");
            ComPtr<IUIAutomationElement> root;
            Check(automation->ElementFromHandle(list, &root), "ElementFromHandle");
            ComPtr<IUIAutomationCondition> all;
            Check(automation->CreateTrueCondition(&all), "CreateTrueCondition");
            ComPtr<IUIAutomationElementArray> found;
            Check(root->FindAll(TreeScope_Descendants, all.Get(), &found), "FindAll");
            int length = 0;
            Check(found->get_Length(&length), "get_Length");
            for (int i = 0; i < length; ++i) {
                ComPtr<IUIAutomationElement> element;
                Check(found->GetElement(i, &element), "GetElement");
                CONTROLTYPEID type = 0;
                BSTR name = nullptr;
                Check(element->get_CurrentControlType(&type), "get_CurrentControlType");
                Check(element->get_CurrentName(&name), "get_CurrentName");
                const std::wstring text = name ? name : L"";
                SysFreeString(name);
                if (type == UIA_ListItemControlTypeId && result.count++ == 0) result.first = text;
                if (type == UIA_ButtonControlTypeId && text == L"再読み込み") result.reloadButton = true;
            }
        } catch (const std::exception& e) {
            fprintf(stderr, "uia: %s\n", e.what());
        }
        PostThreadMessageW(uiThread, WM_APP, 0, 0);
    });
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0 && !(message.hwnd == nullptr && message.message == WM_APP)) DispatchMessageW(&message);
    client.join();
    return result;
}

// マウスは動かさず、通知とメッセージを直接送って、自前の処理を確かめる。
int SelfTest(TileWindow& window, Decoder& decoder, const std::wstring& shot)
{
    int failures = 0;
    const auto expect = [&](bool ok, const char* what) { printf("%s: %s\n", ok ? "PASS" : "FAIL", what); failures += !ok; };
    const HWND list = window.List();
    UpdateWindow(list);
    const int visible = window.FullyVisible();
    printf("fully visible tiles: %d\n", visible);
    expect(visible == 16, "4x4 tiles fit in one screen");

    SendMessageW(list, WM_KEYDOWN, VK_RIGHT, 0);
    expect(ListView_GetNextItem(list, -1, LVNI_FOCUSED) == 1, "Right key moves to the next tile");
    SendMessageW(list, WM_KEYDOWN, VK_DOWN, 0);
    expect(ListView_GetNextItem(list, -1, LVNI_FOCUSED) == 5, "Down key moves one row");
    SendMessageW(list, WM_KEYDOWN, VK_END, 0);
    expect(ListView_GetNextItem(list, -1, LVNI_FOCUSED) == static_cast<int>(window.Tiles().size()) - 1, "End key moves to the last tile");
    SendMessageW(list, WM_KEYDOWN, VK_HOME, 0);

    const AccessibleItems accessible = ReadAccessibleItems(list);
    printf("UI Automation: %d list items, first \"%ls\", reload button exposed: %s\n", accessible.count, accessible.first.c_str(),
           accessible.reloadButton ? "yes" : "no");
    expect(accessible.count > 0 && accessible.first == window.Tiles()[0].name, "tiles are visible to UI Automation");

    // 1 番目を 7 番目の前へ
    const std::wstring moved = window.Tiles()[0].name;
    NMLISTVIEW drag{};
    drag.hdr = {list, kListId, static_cast<UINT>(LVN_BEGINDRAG)};
    drag.iItem = 0;
    SendMessageW(window.Window(), WM_NOTIFY, kListId, reinterpret_cast<LPARAM>(&drag));
    RECT target{};
    ListView_GetItemRect(list, 6, &target, LVIR_ICON);
    const LPARAM point = MAKELPARAM(target.left + 10, (target.top + target.bottom) / 2);
    SendMessageW(window.Window(), WM_MOUSEMOVE, MK_LBUTTON, point);
    UpdateWindow(list);
    SaveScreenshot(window.Window(), decoder, shot);
    SendMessageW(window.Window(), WM_LBUTTONUP, 0, point);
    expect(window.Tiles()[5].name == moved, "drag moves the tile to the marked position");

    int error = 0;
    while (error < static_cast<int>(window.Tiles().size()) && !window.Tiles()[error].error) ++error;
    const RECT button = window.ButtonRect(error);
    NMITEMACTIVATE click{};
    click.hdr = {list, kListId, static_cast<UINT>(NM_CLICK)};
    click.iItem = error;
    click.ptAction = {(button.left + button.right) / 2, (button.top + button.bottom) / 2};
    SendMessageW(window.Window(), WM_NOTIFY, kListId, reinterpret_cast<LPARAM>(&click));
    expect(!window.Tiles()[error].error, "reload button in the tile works");
    return failures;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        if (argc < 2) {
            fwprintf(stderr, L"usage: proto_tiles <folder> [dpi] [selftest screenshot.png]\n");
            return 2;
        }
        ComInit com;
        Decoder decoder;
        const auto folders = EnumerateFolders(argv[1]);
        if (folders.empty()) throw std::runtime_error("no images");
        std::vector<Tile> tiles;
        for (size_t i = 0; i < 40; ++i) {
            const Folder& folder = folders[i % folders.size()];
            const PageSource& page = folder.pages[i % folder.pages.size()]; // 絵柄を変えて見分けやすくする
            const Bytes bytes = ReadWholeFile(page.path);
            tiles.push_back({folder.name, decoder.Decode(bytes.data.get(), bytes.size, 512, 512), i == 2 || i == 9});
        }
        tiles[4].name = L"とても長いフォルダー名の例_2026年12月_現場写真_確認用_最終版_改訂2";
        const bool selfTest = argc >= 4;
        TileWindow window(std::move(tiles), argc >= 3 ? _wtoi(argv[2]) : 0, selfTest);
        if (selfTest) {
            const int failures = SelfTest(window, decoder, argv[3]);
            DestroyWindow(window.Window());
            return failures == 0 ? 0 : 1;
        }
        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return 0;
    } catch (const std::exception& e) {
        fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
