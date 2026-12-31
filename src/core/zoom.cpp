#include "core/zoom.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace iv {

namespace {
constexpr int kLevels[] = {100, 150, 200, 300, 400};
constexpr int kLastLevel = static_cast<int>(std::size(kLevels)) - 1;
constexpr double kMaxBytes = 256.0 * (1 << 20);
constexpr double kMaxSide = 16384;
} // namespace

int Zoom::Percent() const { return kLevels[level_]; }

bool Zoom::CanZoomIn() const { return level_ < kLastLevel; }

void Zoom::Reset()
{
    level_ = 0;
    offset_ = {};
}

Size Zoom::DisplaySize(Size source, Size area) const
{
    const Size fitted = stretch_ ? Fill(source, area) : Fit(source, area);
    const auto scale = [this](uint32_t side) { return static_cast<uint32_t>(uint64_t{side} * kLevels[level_] / 100); };
    return {scale(fitted.width), scale(fitted.height)};
}

void Zoom::Clamp(Size display, Size area)
{
    const auto clamp = [](double offset, uint32_t inner, uint32_t outer) {
        const double limit = inner > outer ? (double(inner) - outer) / 2 : 0;
        return std::clamp(offset, -limit, limit);
    };
    offset_ = {clamp(offset_.x, display.width, area.width), clamp(offset_.y, display.height, area.height)};
}

bool Zoom::Step(int steps, Point at, Size source, Size area)
{
    const int level = std::clamp(level_ + steps, 0, kLastLevel);
    if (level == level_) return false;
    const double ratio = double(kLevels[level]) / kLevels[level_];
    level_ = level;
    const auto keep = [ratio](double offset, double position, uint32_t side) {
        const double fromCenter = position - side / 2.0;
        return fromCenter - (fromCenter - offset) * ratio;
    };
    offset_ = {keep(offset_.x, at.x, area.width), keep(offset_.y, at.y, area.height)};
    Clamp(DisplaySize(source, area), area);
    return true;
}

void Zoom::Move(double dx, double dy, Size source, Size area)
{
    offset_.x += dx;
    offset_.y += dy;
    Clamp(DisplaySize(source, area), area);
}

Rect Zoom::Place(Size source, Size area) const
{
    const Size display = DisplaySize(source, area);
    Zoom clamped = *this; // 表示領域の大きさが変わった直後も、端の外側を見せない
    clamped.Clamp(display, area);
    Rect r = Center(display, area);
    const auto dx = static_cast<int32_t>(std::lround(clamped.offset_.x)), dy = static_cast<int32_t>(std::lround(clamped.offset_.y));
    r.left += dx;
    r.right += dx;
    r.top += dy;
    r.bottom += dy;
    return r;
}

Size Zoom::DecodeSize(Size source, Size area) const
{
    const Size wanted = Fit(source, DisplaySize(source, area));
    const double pixels = double(wanted.width) * wanted.height;
    const double scale = std::min({1.0, std::sqrt(kMaxBytes / 4 / pixels), kMaxSide / std::max(wanted.width, wanted.height)});
    const auto shrink = [scale](uint32_t side) { return std::max(1u, static_cast<uint32_t>(side * scale)); };
    Size size = scale < 1.0 ? Size{shrink(wanted.width), shrink(wanted.height)} : wanted;
    // 縦横比を保つ丸めで1画素ずれることがある。展開後の大きさと一致するよう、ずれなくなるまで合わせる。
    for (Size next = Fit(source, size); next != size; next = Fit(source, size)) size = next;
    return size;
}

} // namespace iv
