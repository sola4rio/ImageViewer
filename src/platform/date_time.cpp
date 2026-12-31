#include "platform/date_time.h"

#include "platform/win_error.h"

#include <windows.h>

#include <iterator>

namespace iv {

namespace {

constexpr uint64_t kTicksPerSecond = 10'000'000, kUnixEpoch = 11'644'473'600; // FILETIME は1601年から数える
constexpr uint64_t kLastSecond = 253'402'300'799; // 9999年の終わり
constexpr uint64_t kTicksPerDay = 86'400 * kTicksPerSecond;

uint64_t ToTicks(const FILETIME& time) { return uint64_t{time.dwHighDateTime} << 32 | time.dwLowDateTime; }
FILETIME ToFileTime(uint64_t ticks) { return {static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)}; }

// 時差を加えた時刻を、1601年からの日数で表す。失敗したら 0
uint64_t LocalDay(uint64_t utcTicks, const DYNAMIC_TIME_ZONE_INFORMATION* zone)
{
    const FILETIME time = ToFileTime(utcTicks);
    SYSTEMTIME utc{}, local{};
    FILETIME shifted{};
    if (!FileTimeToSystemTime(&time, &utc) || !SystemTimeToTzSpecificLocalTimeEx(zone, &utc, &local) || !SystemTimeToFileTime(&local, &shifted)) return 0;
    return ToTicks(shifted) / kTicksPerDay;
}

} // namespace

uint64_t UtcSeconds()
{
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const uint64_t seconds = (uint64_t{now.dwHighDateTime} << 32 | now.dwLowDateTime) / kTicksPerSecond;
    return seconds > kUnixEpoch ? seconds - kUnixEpoch : 0;
}

std::wstring LocalDateTime(uint64_t utcSeconds)
{
    if (utcSeconds > kLastSecond) return {};
    const uint64_t ticks = (utcSeconds + kUnixEpoch) * kTicksPerSecond;
    const FILETIME time{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    SYSTEMTIME utc{}, local{};
    wchar_t date[80]{}, clock[80]{};
    if (!FileTimeToSystemTime(&time, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local) ||
        !GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, nullptr, date, static_cast<int>(std::size(date)), nullptr) ||
        !GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, clock, static_cast<int>(std::size(clock)))) {
        LogFailure("LocalDateTime", GetLastError());
        return {};
    }
    return std::wstring(date) + L" " + clock;
}

uint64_t LocalDaysStart(uint64_t utcSeconds, int days, const DYNAMIC_TIME_ZONE_INFORMATION* zone)
{
    constexpr uint64_t kHour = 3600 * kTicksPerSecond;
    if (days < 1 || utcSeconds > kLastSecond) return 0;
    const uint64_t today = LocalDay((utcSeconds + kUnixEpoch) * kTicksPerSecond, zone), back = static_cast<uint64_t>(days) - 1;
    if (today <= back) return 0;
    const uint64_t day = today - back;
    const FILETIME midnight = ToFileTime(day * kTicksPerDay);
    SYSTEMTIME local{}, utc{};
    FILETIME time{};
    if (!FileTimeToSystemTime(&midnight, &local) || !TzSpecificLocalTimeToSystemTimeEx(zone, &local, &utc) || !SystemTimeToFileTime(&utc, &time)) {
        LogFailure("LocalDaysStart", GetLastError());
        return 0;
    }
    // 夏時間の切り替えで、午前0時がないか、2度ある日
    uint64_t start = ToTicks(time);
    if (LocalDay(start, zone) < day) start += kHour;
    else if (LocalDay(start - kHour, zone) == day) start -= kHour;
    const uint64_t seconds = start / kTicksPerSecond;
    return seconds > kUnixEpoch ? seconds - kUnixEpoch : 0;
}

} // namespace iv
