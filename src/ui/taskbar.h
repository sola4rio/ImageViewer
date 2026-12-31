#pragma once

#include <windows.h>

namespace iv {

// 全画面のウィンドウであることを、タスクバーに伝える。伝えないと Windows の推測に任され、タスクバーが手前に残ることがある
void MarkFullscreen(HWND window, bool fullscreen);

} // namespace iv
