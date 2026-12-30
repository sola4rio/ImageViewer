#pragma once
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

namespace proto {

struct HrError : std::runtime_error {
    HrError(HRESULT code, const char* api);
    HRESULT hr;
};

// メモリ不足は std::bad_alloc、それ以外の失敗は HrError を投げる。
void Check(HRESULT hr, const char* api);

struct ComInit {
    ComInit() { Check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx"); }
    ~ComInit() { CoUninitialize(); }
    ComInit(const ComInit&) = delete;
    ComInit& operator=(const ComInit&) = delete;
};

struct HandleCloser {
    using pointer = HANDLE;
    void operator()(HANDLE h) const { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
using UniqueHandle = std::unique_ptr<HANDLE, HandleCloser>;

struct Bytes {
    std::unique_ptr<uint8_t[]> data;
    size_t size = 0;
};

// 32bpp PBGRA、詰めた行。
struct Image {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t displayWidth = 0;  // 画面に出す大きさ。画質を下げた画像では width の約 2 倍
    uint32_t displayHeight = 0;
    bool reduced = false;
    std::unique_ptr<uint8_t[]> pixels;
    size_t ByteCount() const { return size_t{width} * height * 4; }
};

struct Extent {
    uint32_t width = 0;
    uint32_t height = 0;
};

// 縦横比を保って収める。拡大はしない。
Extent Fit(Extent image, uint32_t maxWidth, uint32_t maxHeight);

enum class DecodeMode {
    Transform, // コーデックの縮小機能を使う
    Full,      // 原寸で展開してから縮小する
};

Bytes ReadWholeFile(const std::wstring& path, bool bypassCache = false);

// スレッドごとに 1 つ作る。COM の初期化は呼び出し側で行う。
class Decoder {
public:
    Decoder();
    // 縦横比を保って maxWidth x maxHeight に収める。拡大はしない。
    Image Decode(const uint8_t* data, size_t size, uint32_t maxWidth, uint32_t maxHeight,
                 DecodeMode mode = DecodeMode::Transform, bool reduced = false);
    // 画素を展開せず、向きを反映した縦横の画素数だけを読む。
    Extent Measure(const uint8_t* data, size_t size);
    IWICImagingFactory* Factory() const { return factory_.Get(); }
    // 直前に使った PDF 文書。COM の終了より先に解放するため、thread_local にせずここで持つ。
    std::shared_ptr<void> pdfCache;

private:
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory_;
};

uint32_t PdfPageCount(const std::wstring& path);
Image RenderPdfPage(Decoder& decoder, const std::wstring& path, uint32_t page,
                    uint32_t maxWidth, uint32_t maxHeight, bool reduced = false);

} // namespace proto
