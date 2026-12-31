#include "platform/image_decoder.h"

#include "platform/folder_reader.h"
#include "platform/handles.h"
#include "platform/latest_runner.h"
#include "platform/win_error.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <new>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace iv {

namespace {

constexpr LONGLONG kMaxFileBytes = 1ll << 30;
constexpr DWORD kReadBytes = 1u << 20; // 中止の要求を確かめる間隔

void Check(HRESULT hr, const char* api)
{
    if (SUCCEEDED(hr)) return;
    LogFailure(api, static_cast<DWORD>(hr));
    if (hr == E_OUTOFMEMORY || hr == HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY) ||
        hr == HRESULT_FROM_WIN32(ERROR_COMMITMENT_LIMIT))
        throw std::bad_alloc();
    throw LoadFailure(LoadError::BadImage, api);
}

Size GetSize(IWICBitmapSource* source)
{
    Size size;
    Check(source->GetSize(&size.width, &size.height), "IWICBitmapSource::GetSize");
    if (size.width == 0 || size.height == 0) throw LoadFailure(LoadError::BadImage, "GetSize: empty");
    return size;
}

int ReadOrientation(IWICBitmapFrameDecode* frame)
{
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return 1; // 情報を持たない形式
    PROPVARIANT value;
    PropVariantInit(&value);
    int orientation = 1;
    if (SUCCEEDED(reader->GetMetadataByName(L"System.Photo.Orientation", &value)) && value.vt == VT_UI2)
        orientation = value.uiVal;
    PropVariantClear(&value);
    return orientation;
}

WICBitmapTransformOptions ToTransform(int orientation)
{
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
    if (format == GUID_WICPixelFormat8bppGray) return 1;
    if (format == GUID_WICPixelFormat24bppBGR) return 3;
    if (format == GUID_WICPixelFormat32bppBGR || format == GUID_WICPixelFormat32bppPBGRA) return 4;
    return 0;
}

// コーデックが target 以上の大きさへ縮小しながら展開できる場合だけ、結果を返す。
ComPtr<IWICBitmapSource> DecodeReduced(IWICImagingFactory* factory, IWICBitmapFrameDecode* frame, Size stored, Size target)
{
    ComPtr<IWICBitmapSourceTransform> transform;
    if (FAILED(frame->QueryInterface(IID_PPV_ARGS(&transform)))) return nullptr;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(transform->GetClosestPixelFormat(&format)) || BytesPerPixel(format) == 0) return nullptr;

    for (const uint32_t divisor : {8u, 4u, 2u}) {
        UINT width = stored.width / divisor + (stored.width % divisor != 0);
        UINT height = stored.height / divisor + (stored.height % divisor != 0);
        if (width < target.width || height < target.height) continue;
        if (FAILED(transform->GetClosestSize(&width, &height))) return nullptr;
        if (width < target.width || height < target.height || width >= stored.width) continue;

        ComPtr<IWICBitmap> bitmap;
        Check(factory->CreateBitmap(width, height, format, WICBitmapCacheOnLoad, &bitmap), "CreateBitmap");
        ComPtr<IWICBitmapLock> lock;
        const WICRect all{0, 0, static_cast<INT>(width), static_cast<INT>(height)};
        Check(bitmap->Lock(&all, WICBitmapLockWrite, &lock), "IWICBitmap::Lock");
        UINT stride = 0, bytes = 0;
        BYTE* data = nullptr;
        Check(lock->GetStride(&stride), "IWICBitmapLock::GetStride");
        Check(lock->GetDataPointer(&bytes, &data), "IWICBitmapLock::GetDataPointer");
        Check(transform->CopyPixels(nullptr, width, height, &format, WICBitmapTransformRotate0, stride, bytes, data),
              "IWICBitmapSourceTransform::CopyPixels");
        return bitmap;
    }
    return nullptr;
}

ComPtr<IWICBitmapSource> ToDisplayFormat(IWICImagingFactory* factory, IWICBitmapSource* source)
{
    ComPtr<IWICFormatConverter> converter;
    Check(factory->CreateFormatConverter(&converter), "CreateFormatConverter");
    Check(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom),
          "IWICFormatConverter::Initialize");
    return converter;
}

} // namespace

FileBytes ReadImageFile(const std::wstring& path, const std::stop_token& stop)
{
    std::atomic<uint64_t> done = 0;
    return ReadFileBytes(path, stop, done);
}

FileBytes ReadFileBytes(const std::wstring& path, const std::stop_token& stop, std::atomic<uint64_t>& progress)
{
    const auto fail = [&path](const char* api, DWORD code) {
        LogFailure(api, code, path.c_str());
        throw LoadFailure(ClassifyError(code, GetLocationKind(path)), api);
    };
    const IoCancelScope cancel(stop);
    const auto checkStop = [&stop] {
        if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "ReadImageFile: stopped");
    };

    checkStop();
    const UniqueHandle file(CreateFileW(ExtendedPath(path).c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) fail("CreateFileW", GetLastError());
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.Get(), &length)) fail("GetFileSizeEx", GetLastError());
    if (length.QuadPart > kMaxFileBytes) throw LoadFailure(LoadError::TooLarge, "ReadImageFile: size");

    FileBytes data(static_cast<size_t>(length.QuadPart));
    for (size_t done = 0; done < data.size();) {
        checkStop();
        DWORD read = 0;
        const auto want = static_cast<DWORD>(std::min<size_t>(data.size() - done, kReadBytes));
        if (!ReadFile(file.Get(), data.data() + done, want, &read, nullptr)) fail("ReadFile", GetLastError());
        if (read == 0) fail("ReadFile", ERROR_HANDLE_EOF);
        done += read;
        progress = done;
    }
    return data;
}

namespace {

struct Frame {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapFrameDecode> decoder;
    Size stored;
    int orientation = 1;
};

Frame OpenFrame(std::span<const uint8_t> file)
{
    if (file.empty()) throw LoadFailure(LoadError::BadImage, "OpenFrame: empty file");
    if (file.size() > MAXDWORD) throw LoadFailure(LoadError::TooLarge, "OpenFrame: file size");

    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
          "CoCreateInstance(WICImagingFactory)");
    ComPtr<IWICStream> stream;
    Check(factory->CreateStream(&stream), "CreateStream");
    Check(stream->InitializeFromMemory(const_cast<BYTE*>(file.data()), static_cast<DWORD>(file.size())), // 読み取りにだけ使う
          "IWICStream::InitializeFromMemory");
    ComPtr<IWICBitmapDecoder> decoder;
    Check(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder),
          "CreateDecoderFromStream");
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(decoder->GetFrame(0, &frame), "GetFrame");

    const Size stored = GetSize(frame.Get());
    const int orientation = ReadOrientation(frame.Get());
    return {std::move(factory), std::move(frame), stored, orientation};
}

} // namespace

Size MeasureImage(std::span<const uint8_t> file)
{
    const Frame frame = OpenFrame(file);
    return OrientedSize(frame.stored, frame.orientation);
}

Image DecodeImage(std::span<const uint8_t> file, Size area) { return DecodeImageTo(file, Fit(MeasureImage(file), area)); }

Image DecodeImageTo(std::span<const uint8_t> file, Size size)
{
    const auto [factory, frame, stored, orientation] = OpenFrame(file);
    Image image;
    image.sourceSize = OrientedSize(stored, orientation);
    image.size = size;
    const Size target = OrientedSize(image.size, orientation); // 回転する前の大きさ
    if (image.ByteCount() > UINT32_MAX) throw LoadFailure(LoadError::TooLarge, "DecodeImageTo: output size");

    ComPtr<IWICBitmapSource> source = DecodeReduced(factory.Get(), frame.Get(), stored, target);
    if (!source) {
        source = frame;
        // パレットや CMYK のままでは正しく縮小できないので、先に変換する。
        WICPixelFormatGUID format{};
        Check(frame->GetPixelFormat(&format), "GetPixelFormat");
        if (BytesPerPixel(format) == 0) source = ToDisplayFormat(factory.Get(), frame.Get());
    }
    if (GetSize(source.Get()) != target) {
        ComPtr<IWICBitmapScaler> scaler;
        Check(factory->CreateBitmapScaler(&scaler), "CreateBitmapScaler");
        Check(scaler->Initialize(source.Get(), target.width, target.height, WICBitmapInterpolationModeFant),
              "IWICBitmapScaler::Initialize");
        source = scaler;
    }
    source = ToDisplayFormat(factory.Get(), source.Get());

    if (const WICBitmapTransformOptions transform = ToTransform(orientation); transform != WICBitmapTransformRotate0) {
        // 回転は行をまたいで読むため、先にメモリへ置く。
        ComPtr<IWICBitmap> cached;
        Check(factory->CreateBitmapFromSource(source.Get(), WICBitmapCacheOnLoad, &cached), "CreateBitmapFromSource");
        ComPtr<IWICBitmapFlipRotator> rotator;
        Check(factory->CreateBitmapFlipRotator(&rotator), "CreateBitmapFlipRotator");
        Check(rotator->Initialize(cached.Get(), transform), "IWICBitmapFlipRotator::Initialize");
        source = rotator;
    }

    image.pixels = std::make_unique_for_overwrite<uint8_t[]>(static_cast<size_t>(image.ByteCount()));
    Check(source->CopyPixels(nullptr, image.Stride(), static_cast<UINT>(image.ByteCount()), image.pixels.get()),
          "IWICBitmapSource::CopyPixels");
    return image;
}

Image LoadImageFile(const std::wstring& path, Size area, const std::stop_token& stop)
{
    const FileBytes file = ReadImageFile(path, stop);
    if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "LoadImageFile: stopped");
    return DecodeImage(file, area);
}

} // namespace iv
