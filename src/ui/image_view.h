#pragma once

#include "platform/image_decoder.h"
#include "ui/window.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace iv {

// 画像か、1つの文を表示する領域
class ImageView : public Window<ImageView> {
public:
    explicit ImageView(HWND parent);
    ~ImageView();

    // name は読み上げソフトに伝える名前
    void ShowImage(Image image, const std::wstring& name);
    void ShowText(const std::wstring& text);
    // 表示領域の画素数
    Size Area() const;
    // 今の表示領域に合わせて展開し直す必要があるか
    bool NeedsNewSize() const;

    // 描画を命令した後に呼ぶ。引数は、画像を描いたら true
    void SetPaintObserver(std::function<void(bool image)> observer) { observer_ = std::move(observer); }
    // 描画デバイスを失った状態を再現する。
    void SimulateDeviceLoss();
    bool HasDevice() const { return graphics_ != nullptr; }

private:
    friend class Window<ImageView>;
    struct Graphics;

    std::optional<LRESULT> OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void Paint();
    void Draw();
    void DropGraphics();

    std::optional<Image> image_;
    std::wstring text_;
    std::unique_ptr<Graphics> graphics_;
    std::function<void(bool)> observer_;
};

} // namespace iv
