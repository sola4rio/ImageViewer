#pragma once

#include <chrono>
#include <optional>

namespace iv {

// 全画面での下部バーの表示。使っている間は表示し、離れて1秒で隠す。
class AutoHide {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    static constexpr std::chrono::milliseconds kDelay{1000};

    void Reset() { lastUsed_.reset(); }
    // inUse: マウスが下端かバーの上にある、またはバーにフォーカスがある。戻り値は表示するかどうか
    bool Update(bool inUse, TimePoint now);

private:
    std::optional<TimePoint> lastUsed_;
};

} // namespace iv
