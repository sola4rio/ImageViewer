#include "core/viewer_state.h"

namespace iv {

uint64_t ViewerState::BeginOpen(std::string folder)
{
    folder_ = std::move(folder);
    pages_.reset();
    direction_ = 1;
    navigator_.Reset(0);
    screen_ = Screen::Loading;
    error_ = LoadError::None;
    pageRequest_ = 0;
    return openRequest_ = ++lastRequest_;
}

bool ViewerState::FinishOpen(uint64_t request, LoadError error, PageList pages, size_t start)
{
    if (request == 0 || request != openRequest_) return false;
    openRequest_ = 0;
    if (error == LoadError::None && (!pages || pages->empty())) error = LoadError::NoImages;
    if (error != LoadError::None) {
        screen_ = Screen::Error;
        error_ = error;
        return true;
    }
    pages_ = std::move(pages);
    navigator_.Reset(pages_->size(), start);
    return true;
}

void ViewerState::Refresh(PageList pages, size_t index, bool samePage)
{
    pages_ = std::move(pages);
    navigator_.Reset(pages_->size(), index);
    if (samePage && screen_ == Screen::Page) return;
    screen_ = Screen::Loading;
    error_ = LoadError::None;
    pageRequest_ = 0;
}

void ViewerState::Close()
{
    const uint64_t last = lastRequest_; // 番号は使い回さない
    *this = {};
    lastRequest_ = last;
}

bool ViewerState::MoveBy(int64_t delta) {
    const size_t before = navigator_.Index();
    navigator_.MoveBy(delta);
    return AfterMove(before);
}

bool ViewerState::MoveToFirst() {
    const size_t before = navigator_.Index();
    navigator_.MoveToFirst();
    return AfterMove(before);
}

bool ViewerState::MoveToLast() {
    const size_t before = navigator_.Index();
    navigator_.MoveToLast();
    return AfterMove(before);
}


bool ViewerState::AfterMove(size_t before)
{
    if (navigator_.Index() == before) return false;
    direction_ = navigator_.Index() > before ? 1 : -1;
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
    return pages_ ? (*pages_)[navigator_.Index()].name : std::string();
}

std::string ViewerState::PageId() const
{
    return pages_ ? PagePosition((*pages_)[navigator_.Index()]) : std::string();
}

} // namespace iv
