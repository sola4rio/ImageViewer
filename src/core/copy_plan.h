#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace iv {

// 1フォルダー分の複製の使用量
struct CopyUsage {
    uint64_t accessed = 0; // 最後に見た日時(秒)
    uint64_t bytes = 0;
    int rating = 0;       // 評価(1〜5)。0 なら付けていない
    bool viewing = false; // 最後に開いたフォルダー
};

struct CleanupStep {
    static constexpr uint64_t kAll = UINT64_MAX;
    size_t folder = 0;
    uint64_t bytes = kAll; // 少なくともこの分だけ減らす
    bool operator==(const CleanupStep&) const = default;
};

// 期限を過ぎたもの、容量を超えた分の順に消す(docs/behavior.md 7章)。評価の低い順で、同じ評価なら見た日時の古い順。
// 評価が keepRating 以上のものは、期限を過ぎても残す。0 なら、評価によらず消す。
std::vector<CleanupStep> PlanCleanup(const std::vector<CopyUsage>& folders, uint64_t now, uint64_t keepSeconds, uint64_t capacity, int keepRating);

// folders[self] に need を加えるために消すもの。self より評価の低いものと、同じ評価で self より前に見たものだけを消す。
// それでも足りなければ空を返す。
std::optional<std::vector<CleanupStep>> PlanRoom(const std::vector<CopyUsage>& folders, size_t self, uint64_t need, uint64_t capacity);

// 空きが少なくなったら複製をやめ、十分に戻るまで再開しない。
class DiskSpaceGate {
public:
    DiskSpaceGate(uint64_t low, uint64_t enough) : low_(low), enough_(enough) {}
    // 複製してよければ true
    bool Update(uint64_t free)
    {
        open_ = free >= (open_ ? low_ : enough_);
        return open_;
    }

private:
    uint64_t low_, enough_;
    bool open_ = true;
};

} // namespace iv
