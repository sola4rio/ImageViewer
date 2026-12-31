#pragma once

#include "platform/file_bytes.h"
#include "core/layout.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace iv {

// 展開済みの画像(32 ビット BGRA、アルファ乗算済み)
struct Image {
    Size size;
    Size sourceSize; // 向きを反映した、元の大きさ
    std::unique_ptr<uint8_t[]> pixels;

    uint32_t Stride() const { return size.width * 4; }
    uint64_t ByteCount() const { return uint64_t{size.width} * size.height * 4; }
};

// area に収まる大きさで展開し、EXIF の向きを反映する。COM の初期化が必要。
// 失敗したら LoadFailure か std::bad_alloc を投げる。
Image DecodeImage(std::span<const uint8_t> file, Size area);
// 大きさを指定して展開する。target は向きを反映した後の大きさ
Image DecodeImageTo(std::span<const uint8_t> file, Size target);
// 画像の先頭だけを読み、向きを反映した大きさを調べる。
Size MeasureImage(std::span<const uint8_t> file);

FileBytes ReadImageFile(const std::wstring& path, const std::stop_token& stop);
FileBytes ReadFileBytes(const std::wstring& path, const std::stop_token& stop, std::atomic<uint64_t>& done); // done に、読めた量を書く
Image LoadImageFile(const std::wstring& path, Size area, const std::stop_token& stop);

} // namespace iv
