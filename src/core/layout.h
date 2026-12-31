#pragma once

#include <cstddef>
#include <cstdint>

namespace iv {

struct Size {
    uint32_t width = 0, height = 0;
    bool operator==(const Size&) const = default;
};

struct Rect {
    int32_t left = 0, top = 0, right = 0, bottom = 0;
    bool operator==(const Rect&) const = default;
};

// 縦横比を保って area に収める。拡大はしない。どちらの辺も1以上になる。
Size Fit(Size image, Size area);
// 縦横比を保って、小さければ拡大して、area いっぱいに収める
Size Fill(Size image, Size area);
// area の中央に置く。
Rect Center(Size image, Size area);
// 96 DPI 基準の寸法を画素数に換算する。
int ScaleForDpi(int value, unsigned dpi);

// EXIF の向き(1〜8)のうち、縦横が入れ替わるもの
bool SwapsSides(int orientation);
Size OrientedSize(Size stored, int orientation);

// 先読みで展開する大きさ。reduced なら縦横を半分にする。
Size DecodeTarget(Size source, Size area, bool reduced);
// 展開後のメモリ
uint64_t DecodedBytes(Size size);

// 現在位置を示す横棒の長さ。幅 width のうち、最後のページで全体になる。1ページ以下なら出さないので 0。least は、枚数が多くても見える長さ
int PositionLength(size_t index, size_t count, int width, int least);

} // namespace iv
