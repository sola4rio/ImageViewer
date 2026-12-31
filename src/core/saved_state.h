#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

// 次回の起動でも保つ、フォルダーの一覧。
struct SavedFolder {
    std::string path;       // UTF-8
    std::string lastViewed; // 最後に見た位置(PagePosition)。なければ空
    bool operator==(const SavedFolder&) const = default;
};

struct SavedState {
    std::vector<SavedFolder> folders;
    size_t current = 0; // 選んでいたフォルダー
    bool operator==(const SavedState&) const = default;
};

enum class StateStatus {
    Ok,
    Damaged, // 途切れているか、内容が正しくない
    Newer,   // 新しい版のアプリが書いた。読まず、上書きもしない
};

struct ParsedState {
    StateStatus status = StateStatus::Damaged;
    SavedState state; // Ok のときだけ
};

// UTF-8 のテキスト。1行に1項目で、値はタブで区切る。末尾の行で、途切れていないことを確かめる。
std::string FormatState(const SavedState& state);
ParsedState ParseState(std::string_view text);

} // namespace iv
