#include "core/viewer_state.h"

namespace iv {

uint64_t ViewerState::BeginOpen(std::string folder)
{
    folder_ = std::move(folder);
    pages_.clear();
    navigator_.Reset(0);
    screen_ = Screen::Loading;
    error_ = LoadError::None;
    pageRequest_ = 0;
    return openRequest_ = ++lastRequest_;
}

bool ViewerState::FinishOpen(uint64_t request, LoadError error, std::vector<std::string> pages)
{
    if (request == 0 || request != openRequest_) return false;
    openRequest_ = 0;
    if (error == LoadError::None && pages.empty()) error = LoadError::NoImages;
    if (error != LoadError::None) {
        screen_ = Screen::Error;
        error_ = error;
        return true;
    }
    pages_ = std::move(pages);
    navigator_.Reset(pages_.size());
    return true;
}

bool ViewerState::MoveBy(int64_t delta) { return AfterMove(navigator_.MoveBy(delta)); }
bool ViewerState::MoveToFirst() { return AfterMove(navigator_.MoveToFirst()); }
bool ViewerState::MoveToLast() { return AfterMove(navigator_.MoveToLast()); }

bool ViewerState::AfterMove(bool moved)
{
    if (!moved) return false;
    screen_ = Screen::Loading;
    error_ = LoadError::None;
    pageRequest_ = 0;
    return true;
}

uint64_t ViewerState::BeginPage() { return pageRequest_ = ++lastRequest_; }

bool ViewerState::FinishPage(uint64_t request, LoadError error)
{
    if (request == 0 || request != pageRequest_) return false;
    pageRequest_ = 0;
    if (error != LoadError::None && screen_ == Screen::Page) return false;
    screen_ = error == LoadError::None ? Screen::Page : Screen::Error;
    error_ = error;
    return true;
}

std::string ViewerState::PageName() const
{
    return pages_.empty() ? std::string() : pages_[navigator_.Index()];
}

} // namespace iv
