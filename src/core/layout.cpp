#include "core/layout.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace iv {

namespace {

Size Scale(Size image, Size area, double largest)
{
    if (image.width == 0 || image.height == 0) return {1, 1};
    const double scale = std::min({largest, double(area.width) / image.width, double(area.height) / image.height});
    return {std::max(1u, static_cast<uint32_t>(image.width * scale + 0.5)),
            std::max(1u, static_cast<uint32_t>(image.height * scale + 0.5))};
}

} // namespace

Size Fit(Size image, Size area) { return Scale(image, area, 1.0); }

Size Fill(Size image, Size area) { return Scale(image, area, std::numeric_limits<double>::infinity()); }

Rect Center(Size image, Size area)
{
    const auto place = [](uint32_t inner, uint32_t outer) {
        return static_cast<int32_t>((int64_t{outer} - int64_t{inner}) / 2);
    };
    const int32_t left = place(image.width, area.width), top = place(image.height, area.height);
    return {left, top, left + static_cast<int32_t>(image.width), top + static_cast<int32_t>(image.height)};
}

int ScaleForDpi(int value, unsigned dpi) { return static_cast<int>((int64_t{value} * dpi + 48) / 96); }

bool SwapsSides(int orientation) { return orientation >= 5 && orientation <= 8; }

Size OrientedSize(Size stored, int orientation)
{
    return SwapsSides(orientation) ? Size{stored.height, stored.width} : stored;
}

Size DecodeTarget(Size source, Size area, bool reduced)
{
    const Size size = Fit(source, area);
    return reduced ? Size{std::max(1u, size.width / 2), std::max(1u, size.height / 2)} : size;
}

uint64_t DecodedBytes(Size size) { return uint64_t{size.width} * size.height * 4; }

int PositionLength(size_t index, size_t count, int width, int least)
{
    if (count <= 1 || width <= 0) return 0;
    const double part = static_cast<double>(std::min(index, count - 1) + 1) / static_cast<double>(count);
    return std::min(width, std::max(least, static_cast<int>(std::lround(part * width))));
}

} // namespace iv
