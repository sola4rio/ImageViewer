#include "core/memory_budget.h"
#include "test.h"

using namespace iv;
using namespace std::chrono_literals;

namespace {
constexpr uint64_t kGb = 1ull << 30;
}

TEST(DefaultLimitIsQuarterUpTo4Gb)
{
    CHECK_EQ(DefaultMemoryLimit(8 * kGb), 2 * kGb);
    CHECK_EQ(DefaultMemoryLimit(16 * kGb), 4 * kGb);
    CHECK_EQ(DefaultMemoryLimit(64 * kGb), 4 * kGb);
}

TEST(LimitDropsWhileMemoryIsLow)
{
    MemoryBudget b(4 * kGb);
    const MemoryBudget::TimePoint t{};
    CHECK(!b.Update(5 * kGb, 16 * kGb, t));
    CHECK(b.Update(kGb - 1, 16 * kGb, t)); // 1GB を下回った
    CHECK_EQ(b.Limit(), 3 * kGb);
    CHECK(!b.Update(kGb / 2, 16 * kGb, t + 1s)); // 空き不足だけでは、それ以上下げない
    CHECK(!b.Update(3 * kGb, 16 * kGb, t + 10s));
    CHECK(!b.Update(3 * kGb, 16 * kGb, t + 69s));
    CHECK(b.Update(3 * kGb, 16 * kGb, t + 70s)); // 十分な状態が60秒続いた
    CHECK_EQ(b.Limit(), 4 * kGb);
}

TEST(LowMemoryThresholdDependsOnInstalled)
{
    MemoryBudget b(kGb);
    CHECK(!b.Update(kGb / 2, 4 * kGb, {})); // 4GB の 10% より多い
    CHECK(b.Update(kGb / 4, 4 * kGb, {}));
}

TEST(InterruptedRecoveryStartsOver)
{
    MemoryBudget b(4 * kGb);
    const MemoryBudget::TimePoint t{};
    CHECK(b.Update(kGb / 2, 16 * kGb, t));
    b.Update(3 * kGb, 16 * kGb, t + 1s);
    b.Update(kGb / 2, 16 * kGb, t + 50s);
    CHECK(!b.Update(3 * kGb, 16 * kGb, t + 61s));
    CHECK(!b.Update(3 * kGb, 16 * kGb, t + 120s));
    CHECK(b.Update(3 * kGb, 16 * kGb, t + 121s));
}

TEST(LimitIsNotRestoredWithoutRoom)
{
    // 戻す分(1GB)まで含めて空いていないと、戻した途端にまた不足する
    MemoryBudget b(4 * kGb);
    const MemoryBudget::TimePoint t{};
    CHECK(b.Update(kGb / 2, 16 * kGb, t));
    b.Update(kGb + kGb / 2, 16 * kGb, t + 1s);
    CHECK(!b.Update(kGb + kGb / 2, 16 * kGb, t + 200s));
}

TEST(AllocationFailuresLowerLimitToFloor)
{
    MemoryBudget b(4 * kGb, 5s);
    int steps = 0;
    uint64_t last = b.Limit();
    while (b.ReduceAfterFailure() && steps < 100) {
        CHECK(b.Limit() < last);
        last = b.Limit();
        ++steps;
    }
    CHECK(steps > 3 && steps < 20);
    CHECK(b.Limit() > 0);
    const MemoryBudget::TimePoint t{};
    CHECK(!b.Update(10 * kGb, 16 * kGb, t));
    CHECK(b.Update(10 * kGb, 16 * kGb, t + 5s));
    CHECK_EQ(b.Limit(), 4 * kGb);
}

TEST(ChangedLimitIsUsedImmediately)
{
    MemoryBudget b(4 * kGb);
    const MemoryBudget::TimePoint t{};
    CHECK(b.Update(kGb / 2, 16 * kGb, t));
    b.SetLimit(kGb);
    CHECK_EQ(b.Limit(), kGb);
    CHECK(!b.Update(8 * kGb, 16 * kGb, t + 100s)); // 前の上限には戻さない
    CHECK_EQ(b.Limit(), kGb);
    CHECK(b.Update(kGb / 2, 16 * kGb, t + 101s)); // 空きが少なければ、新しい上限から下げる
    CHECK_EQ(b.Limit(), kGb / 4 * 3);
}
