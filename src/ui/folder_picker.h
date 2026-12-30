#pragma once

#include <windows.h>

#include <optional>
#include <string>

namespace iv {

// Windows 標準の画面で、フォルダーを1つ選ぶ。取り消したら空。画面を開けなければ、そのことを知らせる
std::optional<std::wstring> PickFolder(HWND owner);

} // namespace iv
