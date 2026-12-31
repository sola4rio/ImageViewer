#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace iv {

// 1970年からの秒(UTC)
uint64_t UtcSeconds();
// 利用者の時差と書式で表した、日付と時刻。表せなければ空
std::wstring LocalDateTime(uint64_t utcSeconds);
// utcSeconds の日を1日目として、さかのぼって days 日目が始まる時刻。日付は zone の時差で区切り、空なら利用者の時差を使う。表せなければ 0
uint64_t LocalDaysStart(uint64_t utcSeconds, int days, const DYNAMIC_TIME_ZONE_INFORMATION* zone = nullptr);

} // namespace iv
