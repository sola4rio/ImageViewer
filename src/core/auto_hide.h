#pragma once

#include "core/layout.h"

#include <chrono>
#include <optional>

namespace iv {

// 全画面で、マウスを寄せた端。角では、下を優先する
enum class ScreenEdge { None, Bottom, Right };
// x と y は、大きさ area の画面の左上からの位置。bottom と right は、端とみなす幅
ScreenEdge EdgeAt(int x, int y, Size area, int bottom, int right);

// 全画面での下部バーと登録解除ボタンの表示。使っている間は表示し、離れて1秒で隠す。
class AutoHide {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    static constexpr std::chrono::milliseconds kDelay{1000};

    void Reset() { lastUsed_.reset(); }
    // inUse: マウスが端かその上にある、またはフォーカスがある。戻り値は表示するかどうか
    bool Update(bool inUse, TimePoint now);

private:
    std::optional<TimePoint> lastUsed_;
};

} // namespace iv
