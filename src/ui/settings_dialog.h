#pragma once

#include "core/settings.h"

#include <windows.h>

#include <optional>
#include <string>
#include <vector>

namespace iv {

struct SettingsContext {
    Settings settings;
    Range memoryRange{};         // MB
    uint64_t defaultMemoryMb = 0;
    std::wstring defaultFolder;  // Settings::copyFolder が空のときの保存先
    std::vector<std::string> opened; // 一覧にあるフォルダー。PathKey の形
};

// 設定画面を出し、OK で確定した内容を返す。取り消したら空
std::optional<Settings> EditSettings(HWND owner, const SettingsContext& context);

} // namespace iv
