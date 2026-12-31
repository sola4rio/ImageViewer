#pragma once

#include <windows.h>

#include <optional>
#include <string>

namespace iv {

// Windows 標準の画面で、フォルダーを1つ選ぶ。取り消したら空。画面を開けなければ、そのことを知らせる
std::optional<std::wstring> PickFolder(HWND owner);
// 評価の CSV の保存先を選ぶ。すでにあるファイルを選んだら、置き換えてよいかを標準の画面が尋ねる
std::optional<std::wstring> PickCsvFile(HWND owner);

} // namespace iv
