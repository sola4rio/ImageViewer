#include "core/layout.h"

#include <algorithm>

namespace iv {

Size Fit(Size image, Size area)
{
    if (image.width == 0 || image.height == 0) return {1, 1};
    const double scale = std::min({1.0, double(area.width) / image.width, double(area.height) / image.height});
    return {std::max(1u, static_cast<uint32_t>(image.width * scale + 0.5)),
            std::max(1u, static_cast<uint32_t>(image.height * scale + 0.5))};
}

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

} // namespace iv
