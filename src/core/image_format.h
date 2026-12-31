#pragma once

#include <string_view>

namespace iv {

// 拡張子で判定する。大文字と小文字は区別しない。
bool IsSupportedImage(std::string_view fileName);
bool IsPdf(std::string_view fileName);

} // namespace iv
