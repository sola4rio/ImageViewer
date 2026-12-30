#include "ui/image_view.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <stdexcept>

using Microsoft::WRL::ComPtr;

namespace iv {

namespace {

constexpr UINT_PTR kRestoreTimer = 1;
constexpr UINT kRestoreIntervalMs = 200;
constexpr int kTextSize = 16; // 96 DPI 基準
constexpr int kTextMargin = 24;
constexpr COLORREF kBackground = RGB(32, 32, 32);
constexpr COLORREF kText = RGB(240, 240, 240);

struct GraphicsFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void Check(HRESULT hr, const char* api)
{
    if (SUCCEEDED(hr)) return;
    LogFailure(api, static_cast<DWORD>(hr));
    throw GraphicsFailure(api);
}

bool HighContrast()
{
    HIGHCONTRASTW info{sizeof info};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof info, &info, 0) && (info.dwFlags & HCF_HIGHCONTRASTON);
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
        Check(context->CreateSolidColorBrush(ToColor(kText), &brush), "CreateSolidColorBrush");
        Check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &write), "DWriteCreateFactory");
        AttachBackBuffer();
    }

    ~Graphics()
    {
        // 同じウィンドウに作り直せるよう、スワップチェーンを確実に手放す。
        context.Reset();
        bitmap.Reset();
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

    void DrawMessage(const std::wstring& text, COLORREF color)
    {
        const UINT dpi = GetDpiForWindow(hwnd);
        NONCLIENTMETRICSW metrics{sizeof metrics};
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi);
        ComPtr<IDWriteTextFormat> format;
        Check(write->CreateTextFormat(metrics.lfMessageFont.lfFaceName, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                      static_cast<float>(ScaleForDpi(kTextSize, dpi)), L"ja-jp", &format),
              "CreateTextFormat");
        Check(format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER), "SetTextAlignment");
        Check(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), "SetParagraphAlignment");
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
    ComPtr<ID2D1Bitmap1> bitmap; // 表示中の画像
};

ImageView::ImageView(HWND parent)
{
    Create(L"ImageViewerView", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, 0, parent, 0, 0);
}

ImageView::~ImageView() = default;

void ImageView::ShowImage(Image image, const std::wstring& name)
{
    image_ = std::move(image);
    text_.clear();
    if (graphics_) graphics_->bitmap.Reset();
    SetWindowTextW(hwnd_, name.c_str());
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageView::ShowText(const std::wstring& text)
{
    if (!image_ && text_ == text) return;
    image_.reset();
    text_ = text;
    if (graphics_) graphics_->bitmap.Reset();
    SetWindowTextW(hwnd_, text.c_str());
    InvalidateRect(hwnd_, nullptr, FALSE);
}

Size ImageView::Area() const
{
    RECT r{};
    GetClientRect(hwnd_, &r);
    return {static_cast<uint32_t>(r.right), static_cast<uint32_t>(r.bottom)};
}

bool ImageView::NeedsNewSize() const { return image_ && Fit(image_->sourceSize, Area()) != image_->size; }

void ImageView::SimulateDeviceLoss()
{
    DropGraphics();
    SetTimer(hwnd_, kRestoreTimer, kRestoreIntervalMs, nullptr);
}

void ImageView::DropGraphics() { graphics_.reset(); }

std::optional<LRESULT> ImageView::OnMessage(UINT message, WPARAM wParam, LPARAM)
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
    case WM_LBUTTONDOWN: SetFocus(hwnd_); return 0;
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
    }
}

void ImageView::Draw()
{
    Graphics& g = *graphics_;
    const bool highContrast = HighContrast();
    if (image_ && !g.bitmap) {
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        Check(g.context->CreateBitmap({image_->size.width, image_->size.height}, image_->pixels.get(), image_->Stride(),
                                      &properties, &g.bitmap),
              "ID2D1DeviceContext::CreateBitmap");
    }
    g.context->BeginDraw();
    g.context->Clear(ToColor(highContrast ? GetSysColor(COLOR_WINDOW) : kBackground));
    if (image_) {
        // 大きさが変わった直後は、今ある画像を引き伸ばして描く。
        const Rect place = Center(Fit(image_->sourceSize, g.size), g.size);
        g.context->DrawBitmap(g.bitmap.Get(), ToRect(place), 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
    } else {
        g.DrawMessage(text_, highContrast ? GetSysColor(COLOR_WINDOWTEXT) : kText);
    }
    Check(g.context->EndDraw(), "ID2D1DeviceContext::EndDraw");
    Check(g.swapChain->Present(1, 0), "IDXGISwapChain::Present");
    if (observer_) observer_(image_.has_value());
}

} // namespace iv
