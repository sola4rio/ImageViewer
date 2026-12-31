#pragma once

#include "core/rating.h"

#include <cstdint>

namespace iv {

inline constexpr int kFewestFilterDays = 1, kMostFilterDays = 3650;

enum class ViewedFilter { Any, Within, NotWithin, Never }; // 指定しない、N日以内に見た、N日以上見ていない、一度も見ていない

// 一覧の絞り込みの条件。評価と最終閲覧日時の、両方に当てはまるものを表示する(docs/behavior.md 5.5)
struct FolderFilter {
    RatingSet ratings; // 空なら、評価では絞り込まない
    ViewedFilter viewed = ViewedFilter::Any;
    int days = 0; // Within と NotWithin だけで使う

    constexpr bool Empty() const { return ratings.Empty() && viewed == ViewedFilter::Any; }
    constexpr bool UsesDays() const { return viewed == ViewedFilter::Within || viewed == ViewedFilter::NotWithin; }
    // viewedAt が 0 なら、一度も見ていない。since は、今日を含めて days 日間の初めの時刻
    constexpr bool Matches(int rating, uint64_t viewedAt, uint64_t since) const
    {
        if (!ratings.Empty() && !ratings.Contains(rating)) return false;
        const bool within = viewedAt != 0 && viewedAt >= since; // 時計が戻って未来になった日時は、見たばかりとみなす
        switch (viewed) {
        case ViewedFilter::Within: return within;
        case ViewedFilter::NotWithin: return !within;
        case ViewedFilter::Never: return viewedAt == 0;
        default: return true;
        }
    }
    constexpr bool operator==(const FolderFilter& other) const
    {
        return ratings == other.ratings && viewed == other.viewed && (!UsesDays() || days == other.days);
    }
};

} // namespace iv
