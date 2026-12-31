#pragma once

#include "core/rating.h"

#include <windows.h>

#include <array>
#include <optional>
#include <string>

namespace iv {

struct RatingsContext {
    std::array<size_t, kMaxRating + 1> counts{}; // 評価ごとの、一覧にないフォルダーの件数
};

// 評価の選択肢の名前。「★★★(&3) 2件」のように、件数を付ける
std::wstring RatingChoice(int rating, size_t count);

// 「評価から追加」の画面を出す。取り消したら空。「なし」は選べない
std::optional<RatingSet> ChooseRatings(HWND owner, const RatingsContext& context);

} // namespace iv
