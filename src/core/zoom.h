#pragma once

#include "core/layout.h"

namespace iv {

struct Point {
    double x = 0, y = 0;
};

// 拡大の倍率と表示位置。100% は、表示領域に合わせた大きさ。小さい画像は、引き伸ばすときだけ拡大する
class Zoom {
public:
    int Percent() const;
    bool CanZoomIn() const;
    bool CanZoomOut() const { return level_ > 0; }

    void Reset(); // 引き伸ばすかどうかは変えない
    void SetStretch(bool stretch) { stretch_ = stretch; }
    bool Stretch() const { return stretch_; }
    // steps だけ倍率を変える。at(表示領域の座標)にある点が動かないようにする。変わったら true
    bool Step(int steps, Point at, Size source, Size area);
    // 画像を動かす。画像の端より外側は見せない。
    void Move(double dx, double dy, Size source, Size area);

    Rect Place(Size source, Size area) const;
    // この倍率に必要な展開の大きさ。元の大きさと、1枚の上限(256MB、一辺 16384)を超えない。
    Size DecodeSize(Size source, Size area) const;

private:
    Size DisplaySize(Size source, Size area) const;
    void Clamp(Size display, Size area);

    bool stretch_ = false;
    int level_ = 0;
    Point offset_; // 中央からのずれ
};

} // namespace iv
