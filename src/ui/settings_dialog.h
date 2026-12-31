#pragma once

#include "core/app_update.h"
#include "core/settings.h"
#include "platform/copy_store.h"

#include <windows.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace iv {

struct PreloadUsage {
    uint64_t used = 0, limit = 0; // limit は、PC の空きメモリが少ないときに一時的に下がる
};

struct SettingsContext {
    Settings settings;
    Range memoryRange{};         // MB
    uint64_t defaultMemoryMb = 0;
    std::function<PreloadUsage()> preloadUsed; // 空なら示さない
    std::wstring defaultFolder;  // Settings::copyFolder が空のときの保存先
    std::vector<std::string> opened; // 一覧にあるフォルダー。PathKey の形
    std::vector<Size> monitors; // 接続中のモニターの画素数
    // 複製の使用量と全削除。OK を待たずに働く。空なら、複製はない
    std::function<CopyStore::Storage()> copiesUsed;
    std::function<void()> clearCopies, cancelClearing;
    std::function<size_t()> unreachable; // 複製を消すと見られなくなるフォルダーの数
    std::function<bool(HWND owner, const CopyStore::Storage& used, size_t unreachable)> confirmClearCopies; // 空なら確認画面を出す
    std::string version; // 起動しているアプリの版
    // 更新。OK を待たずに働く。空なら、確かめられない
    std::function<UpdateState()> update;
    std::function<void()> checkUpdate, startUpdate;
};

// 設定画面を出し、OK で確定した内容を返す。取り消したら空
std::optional<Settings> EditSettings(HWND owner, const SettingsContext& context);

} // namespace iv
