#pragma once

#include "core/layout.h"

#include <vector>

namespace iv {

// 接続中のモニターの画素数。順番は決まっていない。スレッドの DPI の扱いが Per-Monitor V2 であること
std::vector<Size> MonitorSizes();

} // namespace iv