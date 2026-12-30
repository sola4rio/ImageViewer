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
};

struct CleanupStep {
    static constexpr uint64_t kAll = UINT64_MAX;
    size_t folder = 0;
    uint64_t bytes = kAll; // 少なくともこの分だけ減らす
    bool operator==(const CleanupStep&) const = default;
};

// 期限を過ぎたもの、容量を超えた分(見た日時の古い順)の順に消す(docs/behavior.md 7章)。
std::vector<CleanupStep> PlanCleanup(const std::vector<CopyUsage>& folders, uint64_t now, uint64_t keepSeconds, uint64_t capacity);

// folders[self] に need を加えるために消すもの。self より前に見たフォルダーだけを消し、それでも足りなければ空を返す。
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
