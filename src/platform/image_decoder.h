#pragma once

#include "core/layout.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <string>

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
Image LoadImageFile(const std::wstring& path, Size area, const std::stop_token& stop);

} // namespace iv
