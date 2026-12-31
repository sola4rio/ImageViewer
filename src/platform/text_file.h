#pragma once

#include <windows.h>

#include <cstdint>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace iv {

// アプリが保存するファイルの読み書き。書き込みは、成功なら ERROR_SUCCESS、失敗ならエラーコードを返す(ログにも残す)。

enum class ReadStatus { Ok, Missing, Failed };
// 大きすぎるファイルは、空の内容として返す
ReadStatus ReadTextFile(const std::wstring& path, std::string& text);

// 一時ファイルに書いてから置き換える。失敗しても、前の内容が残る
DWORD ReplaceTextFile(const std::wstring& path, std::string_view text);
// 利用者が選んだ場所に書き出す。隣に、ほかのファイルと重ならない名前で書いてから置き換える。失敗か中止なら、前の内容が残る
DWORD ExportTextFile(const std::wstring& path, std::string_view text, const std::stop_token& stop = {});
DWORD AppendTextFile(const std::wstring& path, std::string_view text);
// ディスクに書き終えたことは確かめない
DWORD WriteNewFile(const std::wstring& path, std::span<const uint8_t> data);

} // namespace iv
