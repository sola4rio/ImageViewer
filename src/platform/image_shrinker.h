#pragma once

#include "core/layout.h"
#include "platform/file_bytes.h"

#include <cstdint>
#include <optional>
#include <span>

namespace iv {

struct ShrunkImage {
    FileBytes bytes;
    Size original; // 向きを反映した、元の大きさ
};

// JPEG と PNG を、同じ形式のまま area に収まる大きさへ縮める。向きは画素に反映し、色の情報は引き継ぐ(docs/behavior.md 7.4)。
// 縮める必要がないか、対象外の形式か、容量が減らなければ空。COM の初期化が必要。
// 失敗したら LoadFailure か std::bad_alloc を投げる。
std::optional<ShrunkImage> ShrinkImage(std::span<const uint8_t> file, Size area);

} // namespace iv
