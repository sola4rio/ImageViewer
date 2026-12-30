#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace iv {

struct HistoryEntry {
    std::string path; // UTF-8
    uint64_t viewedAt = 0;
    bool listed = false; // 一覧に登録済み
};

// 画面が使う処理。どれも、画面を出している間に、同じスレッドから呼ぶ
struct HistoryContext {
    std::function<std::vector<HistoryEntry>()> entries; // 新しい順
    std::function<void(const std::vector<std::string>& paths)> add, remove; // 一覧に登録し直す、履歴から消す
    std::function<void()> clear;
    std::function<bool(HWND owner, size_t count)> confirmClear; // 空なら確認画面を出す
};

// 履歴の画面を出し、開くフォルダーを返す。開かずに閉じたら空
std::optional<std::string> ShowHistory(HWND owner, const HistoryContext& context);

} // namespace iv
