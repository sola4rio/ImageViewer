#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace iv {

// 搭載メモリの 25%、最大 4GB
uint64_t DefaultMemoryLimit(uint64_t installed);

// 先読みの上限。PC の空きメモリが少ないときと、確保に失敗したときに一時的に下げる(docs/behavior.md 6章)。
class MemoryBudget {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    explicit MemoryBudget(uint64_t limit, std::chrono::milliseconds restoreDelay = std::chrono::seconds(60))
        : base_(limit), limit_(limit), restoreDelay_(restoreDelay) {}

    uint64_t Limit() const { return limit_; }
    // 設定で上限を変えた。下げていた分は、いったん戻す
    void SetLimit(uint64_t limit)
    {
        base_ = limit_ = limit;
        enoughSince_.reset();
    }
    // 空きメモリを定期的に伝える。上限が変わったら true
    bool Update(uint64_t available, uint64_t installed, TimePoint now);
    // 確保に失敗した。これ以上下げられなければ false
    bool ReduceAfterFailure();

private:
    uint64_t base_;
    uint64_t limit_;
    std::chrono::milliseconds restoreDelay_;
    std::optional<TimePoint> enoughSince_;
};

} // namespace iv
