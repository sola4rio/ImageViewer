#pragma once

#include <cstdint>
#include <string>

namespace iv {

// 3桁ごとに区切る。「3,456」
std::string FormatCount(uint64_t count);
// 「12.3 GB」「345 MB」。1MB に満たない端数は切り上げ、少しでもあれば 0 にしない
std::string FormatBytes(uint64_t bytes);

} // namespace iv
