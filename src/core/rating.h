#pragma once

namespace iv {

inline constexpr int kMaxRating = 5; // 評価は 1〜5。0 は「なし」

// 1つ上(delta が 1)か下(-1)の評価。「なし」と★5は隣り合う
constexpr int StepRating(int rating, int delta) { return (rating + delta + kMaxRating + 1) % (kMaxRating + 1); }

// 評価の組。絞り込みと、評価から追加で使う
class RatingSet {
public:
    constexpr void Add(int rating) { bits_ |= 1u << rating; }
    constexpr bool Contains(int rating) const { return (bits_ >> rating & 1) != 0; }
    constexpr bool Empty() const { return bits_ == 0; }
    bool operator==(const RatingSet&) const = default;

private:
    unsigned bits_ = 0;
};

} // namespace iv
