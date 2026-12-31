#pragma once

#include <windows.h>

#include <optional>
#include <string>
#include <vector>

namespace iv {

// Windows 標準の画面で、フォルダーを1つ選ぶ。取り消したら空。画面を開けなければ、そのことを知らせる
std::optional<std::wstring> PickFolder(HWND owner);
// 複数を選べる。start は最初に開く場所で、応答を待つことがあるので、開けると分かっているものを渡す。空なら Windows に任せる
std::vector<std::wstring> PickFolders(HWND owner, const std::wstring& start);
// 評価の CSV の保存先を選ぶ。すでにあるファイルを選んだら、置き換えてよいかを標準の画面が尋ねる
std::optional<std::wstring> PickCsvFile(HWND owner);

} // namespace iv
