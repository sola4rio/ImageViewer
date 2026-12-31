#include "core/auto_hide.h"

namespace iv {

ScreenEdge EdgeAt(int x, int y, Size area, int bottom, int right)
{
    const int64_t width = area.width, height = area.height;
    if (x < 0 || y < 0 || x >= width || y >= height) return ScreenEdge::None; // 隣のモニター
    return y >= height - bottom ? ScreenEdge::Bottom : x >= width - right ? ScreenEdge::Right : ScreenEdge::None;
}

bool AutoHide::Update(bool inUse, TimePoint now)
{
    if (inUse) lastUsed_ = now;
    return lastUsed_ && now - *lastUsed_ < kDelay;
}

} // namespace iv
