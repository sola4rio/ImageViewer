#include "core/navigator.h"
#include "test.h"

#include <cstdint>

using namespace iv;

TEST(NavigatorStopsAtEnds)
{
    Navigator n;
    n.Reset(3);
    CHECK(!n.CanMoveBack());
    CHECK(!n.MoveBy(-1));
    CHECK(n.MoveBy(1));
    CHECK(n.CanMoveBack() && n.CanMoveForward());
    CHECK(n.MoveBy(1));
    CHECK(!n.CanMoveForward());
    CHECK(!n.MoveBy(1));
    CHECK_EQ(n.Index(), 2u);
}

TEST(NavigatorJumps)
{
    Navigator n;
    n.Reset(500);
    CHECK(n.MoveToLast());
    CHECK_EQ(n.Index(), 499u);
    CHECK(!n.MoveToLast());
    CHECK(n.MoveToFirst());
    CHECK(!n.MoveToFirst());
    CHECK(n.MoveBy(10) && n.Index() == 10);
    CHECK(n.MoveBy(1000) && n.Index() == 499);
    CHECK(n.MoveBy(INT64_MIN) && n.Index() == 0);
    CHECK(n.MoveBy(INT64_MAX) && n.Index() == 499);
}

TEST(NavigatorEmptyAndSingle)
{
    Navigator n;
    for (const size_t count : {size_t{0}, size_t{1}}) {
        n.Reset(count);
        CHECK(!n.MoveBy(1) && !n.MoveBy(-1) && !n.MoveToFirst() && !n.MoveToLast());
        CHECK(!n.CanMoveBack() && !n.CanMoveForward());
        CHECK_EQ(n.Index(), 0u);
    }
}

TEST(NavigatorResetReturnsToFirst)
{
    Navigator n;
    n.Reset(10);
    CHECK(n.MoveToLast());
    n.Reset(5);
    CHECK_EQ(n.Index(), 0u);
    CHECK_EQ(n.Count(), 5u);
}
