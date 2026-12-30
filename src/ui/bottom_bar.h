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
    void SetFullscreen(bool fullscreen);
    // DPI、配色、フォントが変わったときに作り直す。
    void Rebuild();
    int Height() const;

    bool HasFocus() const { return GetFocus() == toolbar_; }
    void TakeFocus();

private:
    friend class Window<BottomBar>;

    std::optional<LRESULT> OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void Center();
    UniqueImageList MakeIcons(int size, COLORREF color) const;

    HWND toolbar_ = nullptr; // このウィンドウの子なので、一緒に破棄される
    HWND label_ = nullptr;   // toolbar_ の子
    UniqueFont font_;
    UniqueImageList icons_, disabledIcons_;
    std::wstring page_;
    bool canMoveBack_ = false, canMoveForward_ = false;
    bool fullscreen_ = false;
};

} // namespace iv
