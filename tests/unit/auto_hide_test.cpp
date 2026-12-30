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
