#pragma once

#include <cstdint>
#include <string>

namespace iv {

// 1970年からの秒(UTC)
uint64_t UtcSeconds();
// 利用者の時差と書式で表した、日付と時刻。表せなければ空
std::wstring LocalDateTime(uint64_t utcSeconds);

} // namespace iv
