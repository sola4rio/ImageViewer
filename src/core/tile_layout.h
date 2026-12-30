#pragma once

#include "core/layout.h"

#include <cstddef>

namespace iv {

// 一覧モードのタイル。約 4×4 件が収まる大きさにする(docs/spec.md 4.1)。
struct TileLayout {
    static constexpr size_t kRows = 4; // 1画面の行数
    size_t columns = 1;
    Size cell;    // 1マス。余白を含む
    Size picture; // 画像を置く広さ
    int margin = 0;  // マスの端から画像まで
    int caption = 0; // 画像の下の、名前の行の高さ
};

// area はスクロールバーを含む広さ。
TileLayout LayOutTiles(Size area, uint32_t scrollBarWidth, unsigned dpi);

// 一覧の先頭を原点とする位置に最も近い、タイルの間。戻り値は「どのタイルの前か」で、count なら末尾
size_t InsertionIndex(const TileLayout& layout, int64_t x, int64_t y, size_t count);

} // namespace iv
