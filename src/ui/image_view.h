#pragma once

#include "core/zoom.h"
#include "platform/image_decoder.h"
#include "ui/window.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace iv {

// 画像か、1つの文を表示する領域
class ImageView : public Window<ImageView> {
public:
    using ImagePtr = std::shared_ptr<const Image>;

    explicit ImageView(HWND parent);
    ~ImageView();

    // name は読み上げソフトに伝える名前。同じページの差し替えでは、拡大の状態を保つ
    void ShowImage(ImagePtr image, const std::wstring& name);
    void ShowText(const std::wstring& text);
    // 左上の隅に目印を出す。空なら消す。読み上げソフトにも伝える
    void SetMark(const std::wstring& mark);
    // 印の右(印がなければ左上)に、しばらく示す文。空なら消す
    void SetNote(const std::wstring& note);
    const std::wstring& Note() const { return note_; }
    const std::wstring& Mark() const { return mark_; }
    // 次に表示しそうな画像を、GPU へ転送しておく。渡さなかったものは手放す。
    void Prepare(std::vector<ImagePtr> images);
    // GPU へ転送した量
    uint64_t UploadedBytes() const;
    uint64_t DetailBytes() const { return detail_ ? detail_->ByteCount() : 0; }

    // 拡大。steps は段階の数。at がなければ中央を基準にする
    void ZoomBy(int steps, std::optional<Point> at = {});
    void ResetZoom();
    // 表示領域より小さい画像を、引き伸ばして見せる
    void SetStretch(bool stretch);
    const Zoom& ZoomState() const { return zoom_; }
    // 今の倍率で鮮明に見せるために必要な大きさ。今ある画像で足りるか、画像がなければ空
    std::optional<Size> WantedDetail() const;
    void ShowDetail(ImagePtr detail);
    void SetZoomObserver(std::function<void()> observer) { zoomObserver_ = std::move(observer); }

    // 下端に重ねる現在位置。count が1以下なら出さない
    void SetPosition(size_t index, size_t count);
    std::pair<size_t, size_t> ShownPosition() const { return {index_, count_}; }

    // 表示領域の画素数
    Size Area() const;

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
    void DropUnusedBitmaps();
    void DropGraphics();
    void SetName(std::wstring name);

    ImagePtr image_;
    ImagePtr detail_; // 拡大用に大きく展開した、同じページの画像
    std::vector<ImagePtr> prepared_;
    std::wstring text_;
    size_t index_ = 0, count_ = 0;
    std::wstring name_, mark_, note_;
    Zoom zoom_;
    std::optional<POINT> drag_; // 動かしている間の、前回の位置
    std::unique_ptr<Graphics> graphics_;
    std::function<void(bool)> observer_;
    std::function<void()> zoomObserver_;
};

} // namespace iv
