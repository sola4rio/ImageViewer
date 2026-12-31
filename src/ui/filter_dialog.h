#pragma once

#include "core/folder_filter.h"

#include <windows.h>

#include <array>
#include <functional>
#include <optional>

namespace iv {

struct FilterContext {
    FolderFilter chosen;
    std::array<size_t, kMaxRating + 1> counts{}; // 評価ごとの、登録中のフォルダーの件数
    std::function<size_t(const FolderFilter&)> matching; // 条件に当てはまる件数
};

// 絞り込みの条件を選ぶ画面を出す。取り消したら空
std::optional<FolderFilter> ChooseFilter(HWND owner, const FilterContext& context);

} // namespace iv
