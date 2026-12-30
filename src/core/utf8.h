#pragma once

#include <string>
#include <string_view>

namespace iv {

// Windows のファイル名は、対になっていないサロゲートを含みうる。
// それも失わずに往復できるよう、単独のサロゲートも3バイトで表す(WTF-8)。
std::string ToUtf8(std::wstring_view text);
// 不正なバイトは U+FFFD に置き換える。
std::wstring ToWide(std::string_view text);

} // namespace iv
