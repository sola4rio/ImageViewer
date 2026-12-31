#include "platform/date_time.h"
#include "test.h"

#include <string_view>

using namespace iv;

namespace {

// Windows に登録された時差。PC の設定は変えない
DYNAMIC_TIME_ZONE_INFORMATION Zone(std::wstring_view name)
{
    DYNAMIC_TIME_ZONE_INFORMATION zone{};
    for (DWORD i = 0; EnumDynamicTimeZoneInformation(i, &zone) == ERROR_SUCCESS; ++i)
        if (name == zone.TimeZoneKeyName) return zone;
    CHECK(!"time zone not found");
    return {};
}

} // namespace

TEST(DaysStartAtLocalMidnight)
{
    const auto zone = Zone(L"Tokyo Standard Time");
    constexpr uint64_t kMidnight = 1'798'642'800; // 2026-12-31 00:00 +09:00
    for (const uint64_t now : {kMidnight, kMidnight + 43'200, kMidnight + 86'399}) {
        CHECK_EQ(LocalDaysStart(now, 1, &zone), kMidnight);
        CHECK_EQ(LocalDaysStart(now, 7, &zone), kMidnight - 6 * 86'400);
        CHECK_EQ(LocalDaysStart(now, 3650, &zone), kMidnight - 3649 * uint64_t{86'400});
    }
    CHECK_EQ(LocalDaysStart(kMidnight - 1, 1, &zone), kMidnight - 86'400);
    CHECK_EQ(LocalDaysStart(kMidnight + 86'400, 1, &zone), kMidnight + 86'400);
}

TEST(DaysStartFollowsDaylightSaving)
{
    const auto pacific = Zone(L"Pacific Standard Time");
    constexpr uint64_t kSpring = 1'772'956'800; // 2026-03-08 00:00 -08:00。2時に始まる
    CHECK_EQ(LocalDaysStart(kSpring + 12 * 3600, 1, &pacific), kSpring);
    CHECK_EQ(LocalDaysStart(kSpring + 23 * 3600, 1, &pacific), kSpring + 23 * 3600); // 23時間の日
    CHECK_EQ(LocalDaysStart(kSpring + 23 * 3600, 2, &pacific), kSpring);
    constexpr uint64_t kAutumn = 1'793'516'400; // 2026-11-01 00:00 -07:00。2時に終わる
    CHECK_EQ(LocalDaysStart(kAutumn + 25 * 3600 - 1, 1, &pacific), kAutumn); // 25時間の日
    CHECK_EQ(LocalDaysStart(kAutumn + 25 * 3600, 2, &pacific), kAutumn);
}

TEST(DaysStartWhereMidnightIsSkipped)
{
    const auto chile = Zone(L"Pacific SA Standard Time");
    constexpr uint64_t kFirst = 1'788'667'200; // 2026-09-06 01:00 -03:00。前日の24時に、1時へ進む
    CHECK_EQ(LocalDaysStart(kFirst + 3600, 1, &chile), kFirst);
    CHECK_EQ(LocalDaysStart(kFirst - 1, 1, &chile), kFirst - 86'400);
}

TEST(DaysStartOutOfRangeIsZero)
{
    CHECK_EQ(LocalDaysStart(86'400, 3650), 0u); // 1970年より前は、0 に丸める
    CHECK_EQ(LocalDaysStart(UINT64_MAX, 1), 0u);
    CHECK_EQ(LocalDaysStart(1'000'000'000, 0), 0u);
    CHECK(LocalDaysStart(UtcSeconds(), 1) <= UtcSeconds() && UtcSeconds() - LocalDaysStart(UtcSeconds(), 1) <= 90'000); // 長くても25時間
}
