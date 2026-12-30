#include "core/tile_layout.h"

#include <algorithm>

namespace iv {

namespace {
constexpr uint32_t kColumns = 4;
constexpr int kMinimumWidth = 96, kMinimumHeight = 72, kMargin = 6, kCaption = 22; // 96 DPI 基準
}

TileLayout LayOutTiles(Size area, uint32_t scrollBarWidth, unsigned dpi)
{
    const auto minimumWidth = static_cast<uint32_t>(std::max(1, ScaleForDpi(kMinimumWidth, dpi)));
    const auto minimumHeight = static_cast<uint32_t>(std::max(1, ScaleForDpi(kMinimumHeight, dpi)));
    const uint32_t width = area.width > scrollBarWidth ? area.width - scrollBarWidth : 0;

    TileLayout layout;
    layout.columns = std::clamp(width / minimumWidth, 1u, kColumns);
    layout.cell.width = std::max(minimumWidth, width / static_cast<uint32_t>(layout.columns));
    layout.cell.height = std::max(minimumHeight, area.height / static_cast<uint32_t>(TileLayout::kRows));
    layout.margin = ScaleForDpi(kMargin, dpi);
    layout.caption = ScaleForDpi(kCaption, dpi);
    const auto inner = [&](uint32_t side, int used) {
        return static_cast<uint32_t>(std::max<int64_t>(1, int64_t{side} - used));
    };
    layout.picture = {inner(layout.cell.width, 2 * layout.margin), inner(layout.cell.height, 2 * layout.margin + layout.caption)};
    return layout;
}

size_t InsertionIndex(const TileLayout& layout, int64_t x, int64_t y, size_t count)
{
    const int64_t width = layout.cell.width, height = layout.cell.height;
    const auto columns = static_cast<int64_t>(layout.columns);
    const int64_t row = std::max<int64_t>(0, y) / height;
    const int64_t column = std::min((std::max<int64_t>(0, x) + width / 2) / width, columns);
    return static_cast<size_t>(std::min<int64_t>(row * columns + column, static_cast<int64_t>(count)));
}

} // namespace iv
