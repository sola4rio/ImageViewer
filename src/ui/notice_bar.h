#pragma once

#include "platform/handles.h"
#include "ui/window.h"

#include <string>
#include <vector>

namespace iv {

// 理由、進捗、ボタンを、画像の上に重ねて出す細い帯。押されたボタンは親ウィンドウへ WM_COMMAND で伝える。
class NoticeBar : public Window<NoticeBar> {
public:
    struct Content {
        std::wstring text;
        bool centered = false; // 画面の中央に、ボタンだけを置く
        std::vector<int> commands; // 出すボタン。左から順
        bool signInEnabled = true;
        bool operator==(const Content&) const = default;
    };

    explicit NoticeBar(HWND parent);

    // 変わったら true
    bool Show(Content content);
    bool Visible() const { return !content_.text.empty() || !content_.commands.empty(); }
    bool Centered() const { return content_.centered; }
    // 中央に置くときに必要な大きさ。帯では、高さだけを使う
    SIZE Measure() const;
    void Rebuild();

    bool HasFocus() const { return IsChild(hwnd_, GetFocus()) != FALSE; }
    // 次のボタンへフォーカスを移す。最後のボタンなら false
    bool FocusNext();
    void PressFocused();

private:
    friend class Window<NoticeBar>;

    std::optional<LRESULT> OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void Arrange();
    int WidthOf(const std::wstring& text) const;
    COLORREF Background() const;
    void DrawFocusFrame(HDC dc) const;

    Content content_;
    HWND label_ = nullptr; // 子なので、一緒に破棄される
    std::vector<HWND> buttons_;
    UniqueFont font_;
};

} // namespace iv
