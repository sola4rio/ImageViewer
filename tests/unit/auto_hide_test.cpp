#include "core/auto_hide.h"
#include "test.h"

using namespace iv;
using namespace std::chrono_literals;

TEST(BarHidesOneSecondAfterUse)
{
    AutoHide bar;
    const AutoHide::TimePoint start{};
    CHECK(!bar.Update(false, start)); // 使うまでは出さない
    CHECK(bar.Update(true, start + 1s));
    CHECK(bar.Update(true, start + 10s)); // 使っている間は隠さない
    CHECK(bar.Update(false, start + 10s + 999ms));
    CHECK(!bar.Update(false, start + 11s));
    CHECK(bar.Update(true, start + 20s));
    bar.Reset();
    CHECK(!bar.Update(false, start + 20s));
}

TEST(EdgeIsFoundFromCursor)
{
    const auto at = [](int x, int y) { return EdgeAt(x, y, {1920, 1080}, 44, 72); };
    CHECK(at(1847, 500) == ScreenEdge::None && at(1848, 500) == ScreenEdge::Right && at(1919, 0) == ScreenEdge::Right);
    CHECK(at(1920, 500) == ScreenEdge::None && at(-1, 500) == ScreenEdge::None && at(1919, -1) == ScreenEdge::None); // 隣のモニター
    CHECK(at(500, 1035) == ScreenEdge::None && at(500, 1036) == ScreenEdge::Bottom && at(500, 1080) == ScreenEdge::None);
    CHECK(at(1919, 1035) == ScreenEdge::Right && at(1919, 1036) == ScreenEdge::Bottom); // 角では、下部バーを優先する
}
