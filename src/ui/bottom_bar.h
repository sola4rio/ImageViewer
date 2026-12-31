#pragma once

#include "platform/handles.h"
#include "ui/window.h"

#include <windows.h>

#include <commctrl.h>

#include <string>

namespace iv {

struct ImageListTraits {
    using Type = HIMAGELIST;
    static bool Valid(HIMAGELIST h) { return h != nullptr; }
    static void Close(HIMAGELIST h) { ImageList_Destroy(h); }
};
using UniqueImageList = Unique<ImageListTraits>;

// 下部バー。標準のツールバーを中央に置き、押されたボタンは親ウィンドウへ WM_COMMAND で伝える。
class BottomBar : public Window<BottomBar> {
public:
    explicit BottomBar(HWND parent);

    void SetPage(size_t index, size_t count);
    void SetZoom(int percent, bool canZoomIn, bool canZoomOut);
    void SetFullscreen(bool fullscreen);
    // 一覧を開けるか
    void SetList(bool canOpen);
    // 「すべて再読み込み」「並べ替え」「絞り込み」は、一覧モードだけに出す
    void SetListButtons(bool visible);
    // 絞り込めるか。絞り込んでいる間は、押したままに見せる
    void SetFilter(bool available, bool filtering);
    // 画面上の範囲
    RECT ButtonRect(int command) const;
    // DPI、配色、フォントが変わったときに作り直す。
    void Rebuild();
    int Height() const;

    bool HasFocus() const { return GetFocus() == toolbar_; }
    void TakeFocus();

private:
    friend class Window<BottomBar>;

    std::optional<LRESULT> OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void Center();
    void Enable(int command, bool enabled);
    UniqueImageList MakeIcons(int size, COLORREF color) const;

    HWND toolbar_ = nullptr; // このウィンドウの子なので、一緒に破棄される
    HWND pageLabel_ = nullptr, zoomLabel_ = nullptr; // toolbar_ の子
    UniqueFont font_;
    UniqueImageList icons_, disabledIcons_;
    void PaintBackground(HDC dc) const;
    RECT PositionStrip() const;

    std::wstring page_, zoom_ = L"100%";
    size_t index_ = 0, count_ = 0; // 現在位置
    bool canMoveBack_ = false, canMoveForward_ = false, canZoomIn_ = false, canZoomOut_ = false;
    bool canOpenList_ = false, listButtons_ = false, canFilter_ = false, filtering_ = false;
    bool fullscreen_ = false;
};

} // namespace iv
