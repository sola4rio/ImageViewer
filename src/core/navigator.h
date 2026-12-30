#pragma once

#include <cstddef>
#include <cstdint>

namespace iv {

// 現在のページ。端では止まり、反対側へ回り込まない。
class Navigator {
public:
    // index が範囲外なら先頭にする
    void Reset(size_t count, size_t index = 0);
    // 位置が変わったら true
    bool MoveBy(int64_t delta);
    bool MoveToFirst();
    bool MoveToLast();

    size_t Index() const { return index_; }
    size_t Count() const { return count_; }
    bool CanMoveBack() const { return index_ > 0; }
    bool CanMoveForward() const { return index_ + 1 < count_; }

private:
    bool MoveTo(size_t index);

    size_t index_ = 0;
    size_t count_ = 0;
};

} // namespace iv
