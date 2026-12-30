#include "platform/image_shrinker.h"

#include "platform/win_error.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <new>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace iv {

namespace {

constexpr float kJpegQuality = 0.9f;

void Check(HRESULT hr, const char* api)
{
    if (SUCCEEDED(hr)) return;
    LogFailure(api, static_cast<DWORD>(hr));
    if (hr == E_OUTOFMEMORY || hr == HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY) || hr == HRESULT_FROM_WIN32(ERROR_COMMITMENT_LIMIT)) throw std::bad_alloc();
    throw LoadFailure(LoadError::BadImage, api);
}

ComPtr<IWICBitmapSource> Convert(IWICImagingFactory* factory, IWICBitmapSource* source, const WICPixelFormatGUID& format)
{
    ComPtr<IWICFormatConverter> converter;
    Check(factory->CreateFormatConverter(&converter), "CreateFormatConverter");
    Check(converter->Initialize(source, format, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom), "IWICFormatConverter::Initialize");
    return converter;
}

// 元の色の種類。グレーと CMYK は、カラープロファイルを引き継ぐために RGB と区別する
enum class ColorKind { Rgb, Gray, Other };

ColorKind GetColorKind(IWICImagingFactory* factory, const WICPixelFormatGUID& format)
{
    ComPtr<IWICComponentInfo> component;
    ComPtr<IWICPixelFormatInfo> info;
    UINT channels = 0;
    if (format == GUID_WICPixelFormat8bppGray) return ColorKind::Gray;
    if (FAILED(factory->CreateComponentInfo(format, &component)) || FAILED(component.As(&info)) || FAILED(info->GetChannelCount(&channels))) return ColorKind::Other;
    const bool indexed = format == GUID_WICPixelFormat1bppIndexed || format == GUID_WICPixelFormat2bppIndexed || format == GUID_WICPixelFormat4bppIndexed ||
                         format == GUID_WICPixelFormat8bppIndexed;
    const bool rgb = format == GUID_WICPixelFormat24bppBGR || format == GUID_WICPixelFormat32bppBGR || format == GUID_WICPixelFormat32bppBGRA ||
                     format == GUID_WICPixelFormat24bppRGB || format == GUID_WICPixelFormat32bppRGBA || format == GUID_WICPixelFormat48bppRGB ||
                     format == GUID_WICPixelFormat64bppRGBA || format == GUID_WICPixelFormat48bppBGR || format == GUID_WICPixelFormat64bppBGRA;
    return indexed || (rgb && channels >= 3) ? ColorKind::Rgb : ColorKind::Other;
}

int ReadOrientation(IWICBitmapFrameDecode* frame)
{
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return 1;
    PROPVARIANT value;
    PropVariantInit(&value);
    const bool found = SUCCEEDED(reader->GetMetadataByName(L"System.Photo.Orientation", &value)) && value.vt == VT_UI2;
    const int orientation = found ? value.uiVal : 1;
    PropVariantClear(&value);
    return orientation;
}

WICBitmapTransformOptions ToTransform(int orientation)
{
    constexpr int kTransforms[] = {
        WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
        WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate90,
        WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate270};
    return static_cast<WICBitmapTransformOptions>(orientation >= 1 && orientation <= 8 ? kTransforms[orientation - 1] : 0);
}

void CopyColorProfiles(IWICImagingFactory* factory, IWICBitmapFrameDecode* from, IWICBitmapFrameEncode* to)
{
    UINT count = 0;
    if (FAILED(from->GetColorContexts(0, nullptr, &count)) || count == 0) return; // 情報を持たない
    std::vector<ComPtr<IWICColorContext>> owners(count);
    std::vector<IWICColorContext*> contexts(count);
    for (UINT i = 0; i < count; ++i) {
        Check(factory->CreateColorContext(&owners[i]), "CreateColorContext");
        contexts[i] = owners[i].Get();
    }
    Check(from->GetColorContexts(count, contexts.data(), &count), "GetColorContexts");
    Check(to->SetColorContexts(count, contexts.data()), "SetColorContexts");
}

FileBytes ReadStream(IStream* stream)
{
    STATSTG stat{};
    Check(stream->Stat(&stat, STATFLAG_NONAME), "IStream::Stat");
    if (stat.cbSize.QuadPart > MAXDWORD) throw LoadFailure(LoadError::TooLarge, "ReadStream");
    FileBytes bytes(static_cast<size_t>(stat.cbSize.QuadPart));
    Check(stream->Seek({}, STREAM_SEEK_SET, nullptr), "IStream::Seek");
    ULONG read = 0;
    Check(stream->Read(bytes.data(), static_cast<ULONG>(bytes.size()), &read), "IStream::Read");
    if (read != bytes.size()) throw LoadFailure(LoadError::ReadFailed, "ReadStream");
    return bytes;
}

} // namespace

std::optional<ShrunkImage> ShrinkImage(std::span<const uint8_t> file, Size area)
{
    if (file.empty() || file.size() > MAXDWORD) return std::nullopt;
    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "CoCreateInstance(WICImagingFactory)");
    ComPtr<IWICStream> input;
    Check(factory->CreateStream(&input), "CreateStream");
    Check(input->InitializeFromMemory(const_cast<BYTE*>(file.data()), static_cast<DWORD>(file.size())), "IWICStream::InitializeFromMemory"); // 読み取りにだけ使う
    ComPtr<IWICBitmapDecoder> decoder;
    Check(factory->CreateDecoderFromStream(input.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder), "CreateDecoderFromStream");
    GUID container{};
    Check(decoder->GetContainerFormat(&container), "GetContainerFormat");
    const bool jpeg = container == GUID_ContainerFormatJpeg;
    if (!jpeg && container != GUID_ContainerFormatPng) return std::nullopt;

    ComPtr<IWICBitmapFrameDecode> frame;
    Check(decoder->GetFrame(0, &frame), "GetFrame");
    Size stored;
    Check(frame->GetSize(&stored.width, &stored.height), "GetSize");
    if (stored.width == 0 || stored.height == 0) return std::nullopt;
    const int orientation = ReadOrientation(frame.Get());
    const Size original = OrientedSize(stored, orientation), size = Fit(original, area);
    if (size == original) return std::nullopt;

    WICPixelFormatGUID format{};
    Check(frame->GetPixelFormat(&format), "GetPixelFormat");
    const ColorKind kind = GetColorKind(factory.Get(), format);
    if (kind == ColorKind::Other) return std::nullopt; // 色を保ったまま作り直せないので、そのまま複製する

    // 透明部分の縁に色がにじまないよう、縮小はアルファ乗算済みで行う。
    ComPtr<IWICBitmapSource> source = frame;
    if (kind == ColorKind::Rgb) source = Convert(factory.Get(), source.Get(), jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppPBGRA);
    const Size target = OrientedSize(size, orientation); // 回転する前の大きさ
    ComPtr<IWICBitmapScaler> scaler;
    Check(factory->CreateBitmapScaler(&scaler), "CreateBitmapScaler");
    Check(scaler->Initialize(source.Get(), target.width, target.height, WICBitmapInterpolationModeFant), "IWICBitmapScaler::Initialize");
    source = scaler;
    if (const WICBitmapTransformOptions transform = ToTransform(orientation); transform != WICBitmapTransformRotate0) {
        ComPtr<IWICBitmap> cached;
        Check(factory->CreateBitmapFromSource(source.Get(), WICBitmapCacheOnLoad, &cached), "CreateBitmapFromSource");
        ComPtr<IWICBitmapFlipRotator> rotator;
        Check(factory->CreateBitmapFlipRotator(&rotator), "CreateBitmapFlipRotator");
        Check(rotator->Initialize(cached.Get(), transform), "IWICBitmapFlipRotator::Initialize");
        source = rotator;
    }

    ComPtr<IStream> output;
    Check(CreateStreamOnHGlobal(nullptr, TRUE, &output), "CreateStreamOnHGlobal");
    ComPtr<IWICBitmapEncoder> encoder;
    Check(factory->CreateEncoder(container, nullptr, &encoder), "CreateEncoder");
    Check(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache), "IWICBitmapEncoder::Initialize");
    ComPtr<IWICBitmapFrameEncode> target_frame;
    ComPtr<IPropertyBag2> properties;
    Check(encoder->CreateNewFrame(&target_frame, &properties), "CreateNewFrame");
    if (jpeg) {
        PROPBAG2 option{};
        wchar_t name[] = L"ImageQuality";
        option.pstrName = name;
        VARIANT value{};
        value.vt = VT_R4;
        value.fltVal = kJpegQuality;
        Check(properties->Write(1, &option, &value), "IPropertyBag2::Write");
    }
    Check(target_frame->Initialize(properties.Get()), "IWICBitmapFrameEncode::Initialize");
    Check(target_frame->SetSize(size.width, size.height), "SetSize");
    WICPixelFormatGUID wanted = kind == ColorKind::Gray ? GUID_WICPixelFormat8bppGray : jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    Check(target_frame->SetPixelFormat(&wanted), "SetPixelFormat");
    CopyColorProfiles(factory.Get(), frame.Get(), target_frame.Get());
    source = Convert(factory.Get(), source.Get(), wanted);
    Check(target_frame->WriteSource(source.Get(), nullptr), "WriteSource");
    Check(target_frame->Commit(), "IWICBitmapFrameEncode::Commit");
    Check(encoder->Commit(), "IWICBitmapEncoder::Commit");

    FileBytes bytes = ReadStream(output.Get());
    if (bytes.size() >= file.size()) return std::nullopt;
    return ShrunkImage{std::move(bytes), original};
}

} // namespace iv
