#include "core/folder_filter.h"
#include "test.h"

using namespace iv;

namespace {

FolderFilter Viewed(ViewedFilter viewed, int days = 0, std::initializer_list<int> ratings = {})
{
    FolderFilter filter{{}, viewed, days};
    for (const int rating : ratings) filter.ratings.Add(rating);
    return filter;
}

constexpr uint64_t kSince = 1'000'000;

} // namespace

TEST(FolderFilterWithoutConditionShowsAll)
{
    const FolderFilter filter;
    CHECK(filter.Empty());
    CHECK(filter.Matches(0, 0, 0) && filter.Matches(5, kSince, kSince));
    CHECK(!Viewed(ViewedFilter::Never).Empty() && !Viewed(ViewedFilter::Any, 0, {0}).Empty());
}

TEST(FolderFilterSplitsAtStartOfDay)
{
    const FolderFilter within = Viewed(ViewedFilter::Within, 7), without = Viewed(ViewedFilter::NotWithin, 7);
    CHECK(within.Matches(0, kSince, kSince) && within.Matches(0, kSince + 1, kSince));
    CHECK(!within.Matches(0, kSince - 1, kSince));
    CHECK(within.Matches(0, UINT64_MAX, kSince)); // 未来の日時
    CHECK(!within.Matches(0, 0, kSince) && !within.Matches(0, 0, 0)); // 一度も見ていない
    for (const uint64_t at : {uint64_t{0}, uint64_t{1}, kSince - 1, kSince, kSince + 1, UINT64_MAX})
        for (const uint64_t since : {uint64_t{0}, kSince}) CHECK(within.Matches(0, at, since) != without.Matches(0, at, since)); // 必ず、どちらか一方だけ
}

TEST(FolderFilterFindsNeverViewed)
{
    const FolderFilter never = Viewed(ViewedFilter::Never);
    CHECK(never.Matches(0, 0, kSince) && !never.Matches(0, 1, kSince) && !never.Matches(0, kSince, kSince));
}

TEST(FolderFilterNeedsBothConditions)
{
    const FolderFilter filter = Viewed(ViewedFilter::NotWithin, 30, {4, 5});
    CHECK(filter.Matches(5, kSince - 1, kSince) && filter.Matches(4, 0, kSince));
    CHECK(!filter.Matches(5, kSince, kSince) && !filter.Matches(3, kSince - 1, kSince) && !filter.Matches(0, 0, kSince));
}

TEST(FolderFilterComparesDaysOnlyWhenUsed)
{
    CHECK(Viewed(ViewedFilter::Within, 7) == Viewed(ViewedFilter::Within, 7));
    CHECK(Viewed(ViewedFilter::Within, 7) != Viewed(ViewedFilter::Within, 8));
    CHECK(Viewed(ViewedFilter::Within, 7) != Viewed(ViewedFilter::NotWithin, 7));
    CHECK(Viewed(ViewedFilter::Never, 7) == Viewed(ViewedFilter::Never, 8) && Viewed(ViewedFilter::Any, 7) == FolderFilter());
    CHECK(Viewed(ViewedFilter::Any, 0, {1}) != FolderFilter());
}
