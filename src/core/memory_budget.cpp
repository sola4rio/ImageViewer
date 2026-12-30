#include "core/memory_budget.h"

#include <algorithm>

namespace iv {

namespace {
constexpr uint64_t kGb = 1ull << 30;
constexpr uint64_t kSmallestShare = 64; // 確保に失敗し続けても、本来の 1/64 より下げない
} // namespace

uint64_t DefaultMemoryLimit(uint64_t installed) { return std::min(installed / 4, 4 * kGb); }

bool MemoryBudget::Update(uint64_t available, uint64_t installed, TimePoint now)
{
    const uint64_t low = std::min(kGb, installed / 10);
    const uint64_t before = limit_;
    if (available < low) {
        enoughSince_.reset();
        limit_ = std::min(limit_, base_ / 4 * 3);
    } else if (limit_ < base_) {
        // 戻した分を使い切っても、不足しないことを確かめる。
        if (available < low + (base_ - limit_)) {
            enoughSince_.reset();
        } else if (!enoughSince_) {
            enoughSince_ = now;
        } else if (now - *enoughSince_ >= restoreDelay_) {
            enoughSince_.reset();
            limit_ = base_;
        }
    }
    return limit_ != before;
}

bool MemoryBudget::ReduceAfterFailure()
{
    enoughSince_.reset();
    const uint64_t next = std::max(limit_ / 4 * 3, base_ / kSmallestShare);
    if (next >= limit_) return false;
    limit_ = next;
    return true;
}

} // namespace iv
