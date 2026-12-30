#include "decode.h"

#include <algorithm>
#include <cstdio>
#include <new>

using Microsoft::WRL::ComPtr;

namespace proto {

namespace {

std::string Describe(HRESULT hr, const char* api)
{
    char text[160];
    sprintf_s(text, "%s failed: 0x%08lX", api, static_cast<unsigned long>(hr));
    return text;
}

struct VirtualDeleter {
    void operator()(void* p) const { VirtualFree(p, 0, MEM_RELEASE); }
};

WICBitmapTransformOptions ReadOrientation(IWICBitmapFrameDecode* frame)
{
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return WICBitmapTransformRotate0;
    PROPVARIANT value;
    PropVariantInit(&value);
    USHORT orientation = 1;
    if (SUCCEEDED(reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value)) && value.vt == VT_UI2)
        orientation = value.uiVal;
    PropVariantClear(&value);
    switch (orientation) {
    case 2: return WICBitmapTransformFlipHorizontal;
    case 3: return WICBitmapTransformRotate180;
    case 4: return WICBitmapTransformFlipVertical;
    case 5: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
    case 6: return WICBitmapTransformRotate90;
    case 7: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
    case 8: return WICBitmapTransformRotate270;
    default: return WICBitmapTransformRotate0;
    }
}

UINT BytesPerPixel(const WICPixelFormatGUID& format)
{
    if (format == GUID_WICPixelFormat24bppBGR) return 3;
    if (format == GUID_WICPixelFormat8bppGray) return 1;
    if (format == GUID_WICPixelFormat32bppBGR || format == GUID_WICPixelFormat32bppBGRA ||
        format == GUID_WICPixelFormat32bppPBGRA) return 4;
    return 0;
}

// コーデックが目標以上の大きさに縮小して展開できる場合だけ、結果を返す。
ComPtr<IWICBitmapSource> DecodeReduced(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame,
                                       uint32_t width, uint32_t height, Extent target)
{
    ComPtr<IWICBitmapSourceTransform> transform;
    if (FAILED(frame->QueryInterface(IID_PPV_ARGS(&transform)))) return nullptr;

    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(transform->GetClosestPixelFormat(&format))) return nullptr;
    const UINT bpp = BytesPerPixel(format);
    if (bpp == 0) return nullptr;

    for (const uint32_t divisor : {8u, 4u, 2u}) {
        UINT w = (width + divisor - 1) / divisor;
        UINT h = (height + divisor - 1) / divisor;
        if (w < target.width || h < target.height) continue;
        if (FAILED(transform->GetClosestSize(&w, &h))) return nullptr;
        if (w < target.width || h < target.height || w >= width) continue;

        const uint64_t stride = (uint64_t{w} * bpp + 3) & ~uint64_t{3};
        const uint64_t bytes = stride * h;
        if (bytes > UINT32_MAX) return nullptr;
        ComPtr<IWICBitmap> bitmap;
        Check(factory->CreateBitmap(w, h, format, WICBitmapCacheOnLoad, &bitmap), "CreateBitmap");
        {
            ComPtr<IWICBitmapLock> lock;
            const WICRect all{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
            Check(bitmap->Lock(&all, WICBitmapLockWrite, &lock), "IWICBitmap::Lock");
            UINT lockStride = 0, lockSize = 0;
            BYTE* lockData = nullptr;
            Check(lock->GetStride(&lockStride), "GetStride");
            Check(lock->GetDataPointer(&lockSize, &lockData), "GetDataPointer");
            Check(transform->CopyPixels(nullptr, w, h, &format, WICBitmapTransformRotate0,
                                        lockStride, lockSize, lockData),
                  "IWICBitmapSourceTransform::CopyPixels");
        }
        return bitmap;
    }
    return nullptr;
}

} // namespace

Extent Fit(Extent image, uint32_t maxWidth, uint32_t maxHeight)
{
    const double scale = std::min({1.0, double(maxWidth) / image.width, double(maxHeight) / image.height});
    return {std::max(1u, static_cast<uint32_t>(image.width * scale + 0.5)),
            std::max(1u, static_cast<uint32_t>(image.height * scale + 0.5))};
}

HrError::HrError(HRESULT code, const char* api) : std::runtime_error(Describe(code, api)), hr(code) {}

void Check(HRESULT hr, const char* api)
{
    if (SUCCEEDED(hr)) return;
    if (hr == E_OUTOFMEMORY || hr == HRESULT_FROM_WIN32(ERROR_COMMITMENT_LIMIT) ||
        hr == HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY))
        throw std::bad_alloc();
    throw HrError(hr, api);
}

Bytes ReadWholeFile(const std::wstring& path, bool bypassCache)
{
    const DWORD flags = bypassCache ? FILE_FLAG_NO_BUFFERING : FILE_FLAG_SEQUENTIAL_SCAN;
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, flags, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE) Check(HRESULT_FROM_WIN32(GetLastError()), "CreateFileW");
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.get(), &length)) Check(HRESULT_FROM_WIN32(GetLastError()), "GetFileSizeEx");
    if (length.QuadPart <= 0 || length.QuadPart > (1ll << 30))
        throw HrError(HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE), "ReadWholeFile");
    const auto size = static_cast<size_t>(length.QuadPart);

    Bytes result;
    result.size = size;
    if (!bypassCache) {
        result.data = std::make_unique_for_overwrite<uint8_t[]>(size);
        size_t done = 0;
        while (done < size) {
            DWORD got = 0;
            const auto want = static_cast<DWORD>(std::min<size_t>(size - done, 4u << 20));
            if (!ReadFile(file.get(), result.data.get() + done, want, &got, nullptr))
                Check(HRESULT_FROM_WIN32(GetLastError()), "ReadFile");
            if (got == 0) throw HrError(HRESULT_FROM_WIN32(ERROR_HANDLE_EOF), "ReadFile");
            done += got;
        }
        return result;
    }

    // キャッシュを通さない読み取りは、位置と大きさをセクター境界に揃える。
    const size_t aligned = (size + 65535) & ~size_t{65535};
    std::unique_ptr<void, VirtualDeleter> buffer(VirtualAlloc(nullptr, aligned, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!buffer) throw std::bad_alloc();
    size_t done = 0;
    while (done < size) {
        DWORD got = 0;
        const auto want = static_cast<DWORD>(std::min<size_t>(aligned - done, 1u << 20));
        if (!ReadFile(file.get(), static_cast<uint8_t*>(buffer.get()) + done, want, &got, nullptr))
            Check(HRESULT_FROM_WIN32(GetLastError()), "ReadFile");
        if (got == 0) throw HrError(HRESULT_FROM_WIN32(ERROR_HANDLE_EOF), "ReadFile");
        done += got;
    }
    result.data = std::make_unique_for_overwrite<uint8_t[]>(size);
    std::copy_n(static_cast<uint8_t*>(buffer.get()), size, result.data.get());
    return result;
}

Decoder::Decoder()
{
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory_)),
          "CoCreateInstance(WICImagingFactory)");
}

namespace {

ComPtr<IWICBitmapFrameDecode> OpenFrame(IWICImagingFactory* factory, const uint8_t* data, size_t size)
{
    if (size > MAXDWORD) throw HrError(E_INVALIDARG, "OpenFrame");
    ComPtr<IWICStream> stream;
    Check(factory->CreateStream(&stream), "CreateStream");
    Check(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size)), "InitializeFromMemory");
    ComPtr<IWICBitmapDecoder> decoder;
    Check(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder),
          "CreateDecoderFromStream");
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(decoder->GetFrame(0, &frame), "GetFrame");
    return frame;
}

bool SwapsSides(WICBitmapTransformOptions orientation) { return (orientation & WICBitmapTransformRotate90) != 0; } // 90 度と 270 度

} // namespace

Extent Decoder::Measure(const uint8_t* data, size_t size)
{
    const auto frame = OpenFrame(factory_.Get(), data, size);
    UINT width = 0, height = 0;
    Check(frame->GetSize(&width, &height), "GetSize");
    if (width == 0 || height == 0) throw HrError(E_FAIL, "GetSize");
    return SwapsSides(ReadOrientation(frame.Get())) ? Extent{height, width} : Extent{width, height};
}

Image Decoder::Decode(const uint8_t* data, size_t size, uint32_t maxWidth, uint32_t maxHeight, DecodeMode mode, bool reduced)
{
    const auto frame = OpenFrame(factory_.Get(), data, size);

    UINT width = 0, height = 0;
    Check(frame->GetSize(&width, &height), "GetSize");
    if (width == 0 || height == 0) throw HrError(E_FAIL, "GetSize");

    const WICBitmapTransformOptions orientation = ReadOrientation(frame.Get());
    const bool swapped = SwapsSides(orientation);
    const Extent display = swapped ? Fit({width, height}, maxHeight, maxWidth) : Fit({width, height}, maxWidth, maxHeight);
    const Extent target = reduced ? Extent{std::max(1u, display.width / 2), std::max(1u, display.height / 2)} : display;

    ComPtr<IWICBitmapSource> source;
    if (mode == DecodeMode::Transform) {
        source = DecodeReduced(factory_.Get(), frame.Get(), width, height, target);
    } else {
        ComPtr<IWICBitmap> full;
        Check(factory_->CreateBitmapFromSource(frame.Get(), WICBitmapCacheOnLoad, &full), "CreateBitmapFromSource");
        source = full;
    }
    if (!source) source = frame;

    UINT sourceWidth = 0, sourceHeight = 0;
    Check(source->GetSize(&sourceWidth, &sourceHeight), "GetSize");
    if (sourceWidth != target.width || sourceHeight != target.height) {
        ComPtr<IWICBitmapScaler> scaler;
        Check(factory_->CreateBitmapScaler(&scaler), "CreateBitmapScaler");
        Check(scaler->Initialize(source.Get(), target.width, target.height, WICBitmapInterpolationModeFant),
              "IWICBitmapScaler::Initialize");
        source = scaler;
    }

    ComPtr<IWICFormatConverter> converter;
    Check(factory_->CreateFormatConverter(&converter), "CreateFormatConverter");
    Check(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom),
          "IWICFormatConverter::Initialize");
    source = converter;

    if (orientation != WICBitmapTransformRotate0) {
        // 回転はランダムアクセスになるため、先にメモリへ置く。
        ComPtr<IWICBitmap> cached;
        Check(factory_->CreateBitmapFromSource(source.Get(), WICBitmapCacheOnLoad, &cached), "CreateBitmapFromSource");
        ComPtr<IWICBitmapFlipRotator> rotator;
        Check(factory_->CreateBitmapFlipRotator(&rotator), "CreateBitmapFlipRotator");
        Check(rotator->Initialize(cached.Get(), orientation), "IWICBitmapFlipRotator::Initialize");
        source = rotator;
    }

    Image image;
    image.reduced = reduced;
    image.displayWidth = swapped ? display.height : display.width;
    image.displayHeight = swapped ? display.width : display.height;
    Check(source->GetSize(&image.width, &image.height), "GetSize");
    if (image.ByteCount() > UINT32_MAX) throw HrError(E_INVALIDARG, "Decode");
    image.pixels = std::make_unique_for_overwrite<uint8_t[]>(image.ByteCount());
    Check(source->CopyPixels(nullptr, image.width * 4, static_cast<UINT>(image.ByteCount()), image.pixels.get()),
          "CopyPixels");
    return image;
}

} // namespace proto
