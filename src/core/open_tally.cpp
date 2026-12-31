#include "core/open_tally.h"

namespace iv {

OpenTally::OpenTally(size_t given) : waiting_(given) { Watch(); }

void OpenTally::Count(Result result) { ++(result == Result::Added ? added_ : result == Result::Listed ? listed_ : failed_); }

void OpenTally::CloseParent()
{
    failed_ += unread_;
    inside_ = false;
    remaining_ = unread_ = 0;
    if (waiting_ > 0) --waiting_;
}

void OpenTally::Subfolder(Result result, size_t remaining, size_t unread)
{
    Count(result);
    inside_ = true;
    remaining_ = remaining;
    unread_ = unread;
    Watch();
}

void OpenTally::FinishParent(size_t unread)
{
    unread_ = unread;
    CloseParent();
    Watch();
}

void OpenTally::Finish(Result result)
{
    Count(result);
    CloseParent();
    Watch();
}

OpenTally::Progress OpenTally::Shown() const
{
    const size_t done = added_ + listed_ + Failed();
    if (waiting_ == 0) return {done, done};
    return {done, done + waiting_ - 1 + (inside_ ? remaining_ : 1)};
}

} // namespace iv