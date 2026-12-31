#include "ui/image_view.h"

#include "ui/theme.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <windowsx.h>

#include <algorithm>
#include <map>
#include <new>
#include <stdexcept>

using Microsoft::WRL::ComPtr;

namespace iv {

namespace {

constexpr UINT kUploadMessage = WM_APP + 1; // 1回に1枚ずつ転送し、入力を待たせない
constexpr UINT_PTR kRestoreTimer = 1;
constexpr UINT kRestoreIntervalMs = 200;
constexpr int kTextSize = 16; // 96 DPI 基準
constexpr int kTextMargin = 24;
constexpr int kPositionHeight = 2;
constexpr int kMarkMargin = 12, kMarkPadding = 8, kMarkHeight = 28;

struct GraphicsFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void Check(HRESULT hr, const char* api)
{
    if (SUCCEEDED(hr)) return;
    LogFailure(api, static_cast<DWORD>(hr));
    throw GraphicsFailure(api);
}

D2D1_COLOR_F ToColor(COLORREF c) { return {GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, 1.0f}; }

D2D1_RECT_F ToRect(const Rect& r) { return {float(r.left), float(r.top), float(r.right), float(r.bottom)}; }

} // namespace

// 描画デバイスと、それに依存するもの。失われたら丸ごと作り直す。
struct ImageView::Graphics {
    explicit Graphics(HWND window) : hwnd(window)
    {
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = E_FAIL;
        for (const D3D_DRIVER_TYPE driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            hr = D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
                                   D3D11_SDK_VERSION, &d3d, nullptr, nullptr);
            if (SUCCEEDED(hr)) break;
        }
        Check(hr, "D3D11CreateDevice");

        ComPtr<IDXGIDevice1> dxgi;
        Check(d3d.As(&dxgi), "IDXGIDevice1");
        Check(dxgi->SetMaximumFrameLatency(1), "SetMaximumFrameLatency");
        ComPtr<IDXGIAdapter> adapter;
        Check(dxgi->GetAdapter(&adapter), "GetAdapter");
        ComPtr<IDXGIFactory2> factory;
        Check(adapter->GetParent(IID_PPV_ARGS(&factory)), "IDXGIAdapter::GetParent");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.Scaling = DXGI_SCALING_NONE;
        Check(factory->CreateSwapChainForHwnd(d3d.Get(), hwnd, &desc, nullptr, nullptr, &swapChain), "CreateSwapChainForHwnd");

        ComPtr<ID2D1Factory1> d2d;
        Check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d)), "D2D1CreateFactory");
        ComPtr<ID2D1Device> device;
        Check(d2d->CreateDevice(dxgi.Get(), &device), "ID2D1Factory1::CreateDevice");
        Check(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context), "CreateDeviceContext");
        Check(context->CreateSolidColorBrush(ToColor(kDarkText), &brush), "CreateSolidColorBrush");
        Check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &write), "DWriteCreateFactory");
        AttachBackBuffer();
    }

    ~Graphics()
    {
        // 同じウィンドウに作り直せるよう、スワップチェーンを確実に手放す。
        context.Reset();
        bitmaps.clear();
        swapChain.Reset();
        ComPtr<ID3D11DeviceContext> immediate;
        d3d->GetImmediateContext(&immediate);
        immediate->ClearState();
        immediate->Flush();
    }
    Graphics(const Graphics&) = delete;
    Graphics& operator=(const Graphics&) = delete;

    void AttachBackBuffer()
    {
        ComPtr<IDXGISurface> surface;
        Check(swapChain->GetBuffer(0, IID_PPV_ARGS(&surface)), "IDXGISwapChain::GetBuffer");
        DXGI_SURFACE_DESC desc{};
        Check(surface->GetDesc(&desc), "IDXGISurface::GetDesc");
        size = {desc.Width, desc.Height};
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        ComPtr<ID2D1Bitmap1> target;
        Check(context->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &target), "CreateBitmapFromDxgiSurface");
        context->SetTarget(target.Get());
    }

    void Resize(Size area)
    {
        if (area == size) return;
        context->SetTarget(nullptr);
        Check(swapChain->ResizeBuffers(0, area.width, area.height, DXGI_FORMAT_UNKNOWN, 0), "ResizeBuffers");
        AttachBackBuffer();
    }

    ComPtr<IDWriteTextFormat> TextFormat(UINT dpi) const
    {
        NONCLIENTMETRICSW metrics{sizeof metrics};
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi);
        ComPtr<IDWriteTextFormat> format;
        Check(write->CreateTextFormat(metrics.lfMessageFont.lfFaceName, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      static_cast<float>(ScaleForDpi(kTextSize, dpi)), L"ja-jp", &format),
              "CreateTextFormat");
        Check(format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER), "SetTextAlignment");
        Check(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), "SetParagraphAlignment");
        return format;
    }

    // 左上の隅の、left から右に、地の色を付けて描く。右端の位置を返す
    float DrawMark(const std::wstring& text, float left, COLORREF background, COLORREF color)
    {
        const UINT dpi = GetDpiForWindow(hwnd);
        const float top = float(ScaleForDpi(kMarkMargin, dpi)), padding = float(ScaleForDpi(kMarkPadding, dpi)), height = float(ScaleForDpi(kMarkHeight, dpi));
        ComPtr<IDWriteTextLayout> layout;
        Check(write->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), TextFormat(dpi).Get(), float(size.width), height, &layout), "CreateTextLayout");
        DWRITE_TEXT_METRICS measured{};
        Check(layout->GetMetrics(&measured), "IDWriteTextLayout::GetMetrics");
        const float width = measured.width + 2 * padding;
        Check(layout->SetMaxWidth(width), "IDWriteTextLayout::SetMaxWidth");
        brush->SetColor(ToColor(background));
        context->FillRectangle(D2D1::RectF(left, top, left + width, top + height), brush.Get());
        brush->SetColor(ToColor(color));
        context->DrawTextLayout({left, top}, layout.Get(), brush.Get());
        return left + width;
    }

    void DrawMessage(const std::wstring& text, COLORREF color)
    {
        const UINT dpi = GetDpiForWindow(hwnd);
        const ComPtr<IDWriteTextFormat> format = TextFormat(dpi);
        const float margin = static_cast<float>(ScaleForDpi(kTextMargin, dpi));
        brush->SetColor(ToColor(color));
        context->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format.Get(),
                          D2D1::RectF(margin, 0, std::max(margin, size.width - margin), float(size.height)), brush.Get(),
                          D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }

    HWND hwnd;
    Size size;
    ComPtr<ID3D11Device> d3d;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteFactory> write;
    std::map<ImagePtr, ComPtr<ID2D1Bitmap1>> bitmaps; // 転送済みの画像

    ID2D1Bitmap1* Upload(const ImagePtr& image)
    {
        ComPtr<ID2D1Bitmap1>& bitmap = bitmaps[image];
        if (!bitmap) {
            const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            const HRESULT hr = context->CreateBitmap({image->size.width, image->size.height}, image->pixels.get(), image->Stride(),
                                                     &properties, &bitmap);
            if (FAILED(hr)) bitmaps.erase(image);
            Check(hr, "ID2D1DeviceContext::CreateBitmap");
        }
        return bitmap.Get();
    }
};

ImageView::ImageView(HWND parent)
{
    Create(L"ImageViewerView", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, 0, parent, 0, 0);
}

ImageView::~ImageView() = default;

void ImageView::ShowImage(ImagePtr image, const std::wstring& name)
{
    if (image == image_) return;
    image_ = std::move(image);
    text_.clear();
    SetName(name);
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (zoomObserver_) zoomObserver_();
}

void ImageView::Prepare(std::vector<ImagePtr> images)
{
    prepared_ = std::move(images);
    if (!graphics_) return;
    DropUnusedBitmaps();
    PostMessageW(hwnd_, kUploadMessage, 0, 0);
}

void ImageView::DropUnusedBitmaps()
{
    const auto inUse = [this](const ImagePtr& image) {
        return image == image_ || image == detail_ || std::ranges::find(prepared_, image) != prepared_.end();
    };
    std::erase_if(graphics_->bitmaps, [&](const auto& item) { return !inUse(item.first); });
}

uint64_t ImageView::UploadedBytes() const
{
    uint64_t bytes = 0;
    if (graphics_)
        for (const auto& [image, bitmap] : graphics_->bitmaps) bytes += image->ByteCount();
    return bytes;
}

void ImageView::ZoomBy(int steps, std::optional<Point> at)
{
    if (!image_) return;
    const Size area = Area();
    if (!zoom_.Step(steps, at.value_or(Point{area.width / 2.0, area.height / 2.0}), image_->sourceSize, area)) return;
    if (!zoom_.CanZoomOut()) detail_.reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (zoomObserver_) zoomObserver_();
}

void ImageView::ResetZoom()
{
    drag_.reset();
    detail_.reset();
    if (!zoom_.CanZoomOut()) return;
    zoom_.Reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (zoomObserver_) zoomObserver_();
}

void ImageView::SetStretch(bool stretch)
{
    if (stretch == zoom_.Stretch()) return;
    zoom_.SetStretch(stretch);
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (zoomObserver_) zoomObserver_(); // 拡大中なら、必要な画像の大きさが変わる
}

std::optional<Size> ImageView::WantedDetail() const
{
    if (!image_ || !zoom_.CanZoomOut()) return std::nullopt;
    const Size wanted = zoom_.DecodeSize(image_->sourceSize, Area());
    const Size have = detail_ ? detail_->size : image_->size;
    if (wanted.width <= have.width && wanted.height <= have.height) return std::nullopt;
    return wanted;
}

void ImageView::ShowDetail(ImagePtr detail)
{
    if (!image_ || !zoom_.CanZoomOut()) return;
    detail_ = std::move(detail);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageView::ShowText(const std::wstring& text)
{
    if (!image_ && text_ == text) return;
    image_.reset();
    detail_.reset();
    text_ = text;
    SetName(text);
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (zoomObserver_) zoomObserver_();
}

void ImageView::SetPosition(size_t index, size_t count)
{
    if (count <= 1) index = count = 0;
    if (index == index_ && count == count_) return;
    index_ = index;
    count_ = count;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageView::SetMark(const std::wstring& mark)
{
    if (mark == mark_) return;
    mark_ = mark;
    SetName(name_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageView::SetNote(const std::wstring& note)
{
    if (note == note_) return;
    note_ = note;
    SetName(name_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageView::SetName(std::wstring name)
{
    name_ = std::move(name);
    std::wstring text = name_; // 読み上げにも使う
    for (const std::wstring* added : {&mark_, &note_})
        if (!added->empty()) text += L" (" + *added + L")";
    SetWindowTextW(hwnd_, text.c_str());
}

Size ImageView::Area() const
{
    RECT r{};
    GetClientRect(hwnd_, &r);
    return {static_cast<uint32_t>(r.right), static_cast<uint32_t>(r.bottom)};
}

void ImageView::SimulateDeviceLoss()
{
    DropGraphics();
    SetTimer(hwnd_, kRestoreTimer, kRestoreIntervalMs, nullptr);
}

void ImageView::DropGraphics() { graphics_.reset(); }

std::optional<LRESULT> ImageView::OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        EndPaint(hwnd_, &ps);
        Paint();
        return 0;
    }
    case WM_ERASEBKGND: return 1; // WM_PAINT で全体を描く
    case WM_SIZE: InvalidateRect(hwnd_, nullptr, FALSE); return 0;
    case kUploadMessage:
        if (!graphics_) return 0;
        for (const ImagePtr& image : prepared_) {
            if (graphics_->bitmaps.contains(image)) continue;
            try {
                graphics_->Upload(image);
            } catch (const GraphicsFailure&) {
                SimulateDeviceLoss();
                return 0;
            }
            PostMessageW(hwnd_, kUploadMessage, 0, 0);
            return 0;
        }
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(hwnd_);
        if (image_ && zoom_.CanZoomOut()) {
            drag_ = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            SetCapture(hwnd_);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (!drag_ || !image_) return 0;
        zoom_.Move(GET_X_LPARAM(lParam) - drag_->x, GET_Y_LPARAM(lParam) - drag_->y, image_->sourceSize, Area());
        drag_ = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP:
        if (drag_) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED: drag_.reset(); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lParam) != HTCLIENT || !image_ || !zoom_.CanZoomOut()) return std::nullopt;
        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        return TRUE;
    case WM_TIMER:
        if (wParam != kRestoreTimer) return std::nullopt;
        KillTimer(hwnd_, kRestoreTimer);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_DESTROY: DropGraphics(); return 0;
    default: return std::nullopt;
    }
}

void ImageView::Paint()
{
    const Size area = Area();
    if (area.width == 0 || area.height == 0) return;
    try {
        if (!graphics_) graphics_ = std::make_unique<Graphics>(hwnd_);
        graphics_->Resize(area);
        Draw();
    } catch (const GraphicsFailure&) {
        // デバイスが失われたか、作れなかった。少し待って作り直す。
        SimulateDeviceLoss();
    } catch (const std::bad_alloc&) {
        SetTimer(hwnd_, kRestoreTimer, kRestoreIntervalMs, nullptr); // 少し待って描き直す
    }
}

void ImageView::Draw()
{
    Graphics& g = *graphics_;
    const bool highContrast = HighContrast();
    ID2D1Bitmap1* bitmap = nullptr;
    if (image_) {
        const uint32_t largest = g.context->GetMaximumBitmapSize();
        const bool useDetail = detail_ && detail_->size.width <= largest && detail_->size.height <= largest;
        bitmap = g.Upload(useDetail ? detail_ : image_);
    }
    g.context->BeginDraw();
    g.context->Clear(ToColor(highContrast ? GetSysColor(COLOR_WINDOW) : kDarkBackground));
    if (image_) {
        // 大きさが変わった直後は、今ある画像を引き伸ばして描く。
        const Rect place = zoom_.Place(image_->sourceSize, g.size);
        const bool enlarged = static_cast<uint32_t>(place.right - place.left) > bitmap->GetPixelSize().width;
        g.context->DrawBitmap(bitmap, ToRect(place), 1.0f, zoom_.Stretch() && enlarged ? D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC : D2D1_INTERPOLATION_MODE_LINEAR);
    } else {
        g.DrawMessage(text_, highContrast ? GetSysColor(COLOR_WINDOWTEXT) : kDarkText);
    }
    const UINT dpi = GetDpiForWindow(hwnd_);
    if (const int length = PositionLength(index_, count_, static_cast<int>(g.size.width), ScaleForDpi(kPositionLeast, dpi)); length > 0) {
        const float right = static_cast<float>(g.size.width), bottom = static_cast<float>(g.size.height), top = bottom - static_cast<float>(ScaleForDpi(kPositionHeight, dpi));
        const auto fill = [&](float width, COLORREF color, float opacity) {
            D2D1_COLOR_F translucent = ToColor(color);
            translucent.a = highContrast ? 1.0f : opacity;
            g.brush->SetColor(translucent);
            g.context->FillRectangle(D2D1::RectF(0, top, width, bottom), g.brush.Get());
        };
        fill(right, highContrast ? GetSysColor(COLOR_WINDOW) : RGB(0, 0, 0), 0.5f);
        fill(static_cast<float>(length), highContrast ? GetSysColor(COLOR_HIGHLIGHT) : kFocusOnDark, 0.8f);
    }
    float left = static_cast<float>(ScaleForDpi(kMarkMargin, dpi));
    if (!mark_.empty()) left = float(ScaleForDpi(kMarkPadding, dpi)) + g.DrawMark(mark_, left, highContrast ? GetSysColor(COLOR_HIGHLIGHT) : kMarkBackground, highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : kMarkText);
    if (!note_.empty()) g.DrawMark(note_, left, highContrast ? GetSysColor(COLOR_HIGHLIGHT) : kDarkBackground, highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : kDarkText);
    Check(g.context->EndDraw(), "ID2D1DeviceContext::EndDraw");
    Check(g.swapChain->Present(1, 0), "IDXGISwapChain::Present");
    DropUnusedBitmaps(); // 拡大用の画像は大きいので、使い終えたらすぐに手放す
    if (observer_) observer_(image_ != nullptr);
}

} // namespace iv
