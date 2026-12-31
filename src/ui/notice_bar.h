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
        int progress = -1; // 1000分率。負なら、進み具合の棒を出さない
        bool done = false; // 終わったことの知らせ。緑にする
        bool operator==(const Content&) const = default;
    };

    explicit NoticeBar(HWND parent);

    // 変わったら true
    bool Show(Content content);
    const Content& Shown() const { return content_; }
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
    void DrawGauge(HDC dc) const;
    void DrawFocusFrame(HDC dc) const;

    Content content_;
    RECT gauge_{}; // 進み具合の棒の位置
    HWND label_ = nullptr; // 子なので、一緒に破棄される
    std::vector<HWND> buttons_;
    UniqueFont font_;
};

} // namespace iv
