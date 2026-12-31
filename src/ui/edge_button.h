#pragma once

#include "ui/window.h"

#include <windows.h>

#include <optional>

namespace iv {

// 全画面の右端に重ねる、上下いっぱいの登録解除ボタン(docs/images/unregister-edge.png)。押されたら、親ウィンドウへ WM_COMMAND で伝える。
class EdgeButton : public Window<EdgeButton> {
public:
    EdgeButton(HWND parent, int command);

    int Width() const;
    bool Pressed() const { return pressed_; }
    // 親の右端 right から左へ、上端から height までに置く
    void Place(int right, int height, bool visible);
    // 配色が変わったときに描き直す
    void Rebuild();

private:
    friend class Window<EdgeButton>;

    std::optional<LRESULT> OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void Press(bool pressed, bool inside);
    void Draw();

    int command_;
    SIZE drawn_{}; // 描いてある大きさ
    bool pressed_ = false, inside_ = false;
    ULONGLONG clickedAt_ = 0;
};

} // namespace iv
