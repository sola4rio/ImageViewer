#pragma once

#include <windows.h>

#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace iv::test {

inline void Ok(HRESULT hr)
{
    if (FAILED(hr)) throw std::runtime_error("sample image: HRESULT " + std::to_string(static_cast<unsigned long>(hr)));
}

struct ComScope {
    ComScope() { Ok(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ComScope() { CoUninitialize(); }
};

// 左上=赤、右上=緑、左下=青、右下=白 の画像を作る。
inline std::vector<uint8_t> MakeSample(const GUID& container, UINT width, UINT height)
{
    using Microsoft::WRL::ComPtr;
    std::vector<uint8_t> pixels(size_t{width} * height * 3);
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            const bool right = x >= width / 2, bottom = y >= height / 2;
            uint8_t* p = &pixels[(size_t{y} * width + x) * 3];
            p[0] = bottom ? 255 : 0;                 // B
            p[1] = right ? 255 : 0;                  // G
            p[2] = right == bottom ? 255 : 0;        // R
        }

    ComPtr<IWICImagingFactory> factory;
    Ok(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    ComPtr<IWICBitmap> bitmap;
    Ok(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat24bppBGR, width * 3,
                                       static_cast<UINT>(pixels.size()), pixels.data(), &bitmap));
    ComPtr<IStream> stream;
    Ok(CreateStreamOnHGlobal(nullptr, TRUE, &stream));
    ComPtr<IWICBitmapEncoder> encoder;
    Ok(factory->CreateEncoder(container, nullptr, &encoder));
    Ok(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    Ok(encoder->CreateNewFrame(&frame, nullptr));
    Ok(frame->Initialize(nullptr));
    Ok(frame->WriteSource(bitmap.Get(), nullptr));
    Ok(frame->Commit());
    Ok(encoder->Commit());

    STATSTG stat{};
    Ok(stream->Stat(&stat, STATFLAG_NONAME));
    std::vector<uint8_t> file(static_cast<size_t>(stat.cbSize.QuadPart));
    Ok(stream->Seek({}, STREAM_SEEK_SET, nullptr));
    ULONG read = 0;
    Ok(stream->Read(file.data(), static_cast<ULONG>(file.size()), &read));
    return file;
}

inline std::vector<uint8_t> MakeJpeg(UINT width, UINT height, uint8_t orientation = 1)
{
    std::vector<uint8_t> file = MakeSample(GUID_ContainerFormatJpeg, width, height);
    const uint8_t exif[] = {0xFF, 0xE1, 0, 34, 'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0,
                            0x12, 0x01, 3, 0, 1, 0, 0, 0, orientation, 0, 0, 0, 0, 0, 0, 0};
    file.insert(file.begin() + 2, std::begin(exif), std::end(exif));
    return file;
}

} // namespace iv::test
