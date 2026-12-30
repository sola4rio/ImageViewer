#include "core/navigator.h"

namespace iv {

void Navigator::Reset(size_t count, size_t index)
{
    index_ = index < count ? index : 0;
    count_ = count;
}

bool Navigator::MoveBy(int64_t delta)
{
    if (count_ == 0) return false;
    if (delta < 0) {
        const uint64_t back = 0 - static_cast<uint64_t>(delta);
        return MoveTo(back >= index_ ? 0 : index_ - static_cast<size_t>(back));
    }
    const size_t remaining = count_ - 1 - index_;
    const auto forward = static_cast<uint64_t>(delta);
    return MoveTo(forward >= remaining ? count_ - 1 : index_ + static_cast<size_t>(forward));
}

bool Navigator::MoveToFirst() { return MoveTo(0); }

bool Navigator::MoveToLast() { return MoveTo(count_ == 0 ? 0 : count_ - 1); }

bool Navigator::MoveTo(size_t index)
{
    if (index == index_) return false;
    index_ = index;
    return true;
}

} // namespace iv
