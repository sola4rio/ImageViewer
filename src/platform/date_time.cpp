#include "platform/date_time.h"

#include "platform/win_error.h"

#include <windows.h>

#include <iterator>

namespace iv {

namespace {

constexpr uint64_t kTicksPerSecond = 10'000'000, kUnixEpoch = 11'644'473'600; // FILETIME は1601年から数える
constexpr uint64_t kLastSecond = 253'402'300'799; // 9999年の終わり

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

} // namespace iv
