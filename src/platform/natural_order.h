#pragma once

#include <string_view>

namespace iv {

// エクスプローラーと同じ自然順で比べる。
int CompareNatural(std::string_view a, std::string_view b);

} // namespace iv
