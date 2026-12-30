#pragma once

#include "core/rating.h"

#include <windows.h>

#include <array>
#include <optional>

namespace iv {

struct RatingsContext {
    bool adding = false; // 「評価から追加」。false なら「絞り込み」
    RatingSet chosen;
    std::array<size_t, kMaxRating + 1> counts{}; // 評価ごとの、当てはまるフォルダーの件数
};

// 評価を選ぶ画面を出す。取り消したら空。「評価から追加」では、「なし」は選べない
std::optional<RatingSet> ChooseRatings(HWND owner, const RatingsContext& context);

} // namespace iv
