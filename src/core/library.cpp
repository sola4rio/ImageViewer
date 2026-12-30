#include "core/library.h"

#include <algorithm>

namespace iv {

namespace {

template <class T>
void MoveItem(std::vector<T>& items, size_t from, size_t to)
{
    const auto at = [&](size_t i) { return items.begin() + static_cast<ptrdiff_t>(i); };
    if (from < to) std::rotate(at(from), at(from + 1), at(to + 1));
    else std::rotate(at(to), at(from), at(from + 1));
}

} // namespace

Library::Library(PathKeyFunction pathKey, CompareNames compare) : pathKey_(std::move(pathKey)), compare_(std::move(compare)) {}

std::optional<size_t> Library::IndexOf(uint64_t id) const
{
    const auto it = std::ranges::find(entries_, id, &FolderEntry::id);
    if (it == entries_.end()) return std::nullopt;
    return static_cast<size_t>(it - entries_.begin());
}

std::optional<size_t> Library::Find(std::string_view path) const
{
    const auto it = std::ranges::find(entries_, pathKey_(path), &FolderEntry::key);
    if (it == entries_.end()) return std::nullopt;
    return static_cast<size_t>(it - entries_.begin());
}

size_t Library::Add(std::string path, std::string lastViewed)
{
    if (const auto existing = Find(path)) return *existing;
    // 途中でメモリが足りなくなっても、3つの並びがずれないようにする
    const size_t count = entries_.size();
    if (entries_.capacity() == count) entries_.reserve(count * 2 + 8);
    if (plans_.capacity() == count) plans_.reserve(count * 2 + 8);
    if (sources_.capacity() == count) sources_.reserve(count * 2 + 8);
    FolderEntry entry;
    entry.id = ++lastId_;
    entry.key = pathKey_(path);
    entry.manual = count;
    entry.path = std::move(path);
    entry.lastViewed = std::move(lastViewed);
    entries_.push_back(std::move(entry));
    plans_.emplace_back();
    sources_.emplace_back();
    return count;
}

size_t Library::Move(size_t from, size_t before)
{
    if (order_ != FolderOrder::Manual) return from;
    const size_t to = std::min(before, Count()) - (before > from ? 1 : 0);
    MoveItem(entries_, from, to);
    MoveItem(plans_, from, to);
    MoveItem(sources_, from, to);
    for (size_t i = 0; i < Count(); ++i) entries_[i].manual = i;
    return to;
}

void Library::Remove(size_t index)
{
    const auto offset = static_cast<ptrdiff_t>(index);
    const size_t manual = entries_[index].manual;
    entries_.erase(entries_.begin() + offset);
    plans_.erase(plans_.begin() + offset);
    sources_.erase(sources_.begin() + offset);
    for (FolderEntry& entry : entries_)
        if (entry.manual > manual) --entry.manual;
}

void Library::Arrange(FolderOrder order, const std::function<uint64_t(const FolderEntry&)>& viewedAt)
{
    struct Place {
        uint64_t viewedAt;
        size_t manual, index;
    };
    std::vector<Place> places;
    places.reserve(Count());
    for (size_t i = 0; i < Count(); ++i) places.push_back({order == FolderOrder::Manual ? 0 : viewedAt(entries_[i]), entries_[i].manual, i});
    std::ranges::sort(places, [order](const Place& a, const Place& b) {
        if (a.viewedAt == b.viewedAt) return a.manual < b.manual;
        if (a.viewedAt == 0 || b.viewedAt == 0) return b.viewedAt == 0;
        return order == FolderOrder::Newest ? a.viewedAt > b.viewedAt : a.viewedAt < b.viewedAt;
    });
    // 途中でメモリが足りなくなっても、3つの並びがずれないようにする
    std::vector<FolderEntry> entries;
    std::vector<PlanFolder> plans;
    std::vector<std::vector<Size>> sources;
    entries.reserve(Count());
    plans.reserve(Count());
    sources.reserve(Count());
    for (const Place& place : places) {
        entries.push_back(std::move(entries_[place.index]));
        plans.push_back(std::move(plans_[place.index]));
        sources.push_back(std::move(sources_[place.index]));
    }
    entries_ = std::move(entries);
    plans_ = std::move(plans);
    sources_ = std::move(sources);
    order_ = order;
}

std::vector<size_t> Library::ManualOrder() const
{
    std::vector<size_t> order(Count());
    for (size_t i = 0; i < Count(); ++i) order[entries_[i].manual] = i;
    return order;
}

void Library::Clear(size_t index)
{
    entries_[index].pages.reset();
    entries_[index].error = LoadError::None;
    entries_[index].fromCopy = false;
    plans_[index] = {};
    sources_[index] = {};
}

void Library::SetReading(size_t index)
{
    Clear(index);
    entries_[index].status = FolderStatus::Reading;
}

void Library::SetPages(size_t index, PageList pages)
{
    std::vector<PlanPage> planned(pages->size());
    std::ranges::transform(*pages, planned.begin(), [](const PageInfo& p) { return PlanPage{p.bytes, 0, p.notDownloaded}; });
    std::vector<Size> sources(pages->size());

    Clear(index);
    entries_[index].status = FolderStatus::Ready;
    entries_[index].pages = std::move(pages);
    plans_[index].pages = std::move(planned);
    sources_[index] = std::move(sources);
    UpdateRepresentative(index);
}

void Library::UpdatePages(size_t index, PageList pages, const FolderDiff& diff)
{
    const std::vector<Size> before = sources_[index];
    SetPages(index, std::move(pages));
    for (size_t page = 0; page < diff.previous.size(); ++page)
        if (diff.previous[page] != FolderDiff::kNone && before[diff.previous[page]].width) SetSource(index, page, before[diff.previous[page]]);
}

void Library::SetError(size_t index, LoadError error)
{
    Clear(index);
    entries_[index].status = FolderStatus::Failed;
    entries_[index].error = error;
}

void Library::SetLastViewed(size_t index, std::string name)
{
    entries_[index].lastViewed = std::move(name);
    UpdateRepresentative(index);
}

void Library::UpdateRepresentative(size_t index)
{
    const FolderEntry& entry = entries_[index];
    size_t& representative = plans_[index].representative;
    representative = 0;
    if (!entry.pages || entry.lastViewed.empty()) return;
    const std::vector<PageInfo>& pages = *entry.pages;
    auto it = std::ranges::find(pages, entry.lastViewed, &PageInfo::name);
    if (it == pages.end())
        it = std::ranges::find_if(pages, [&](const PageInfo& p) { return compare_(p.name, entry.lastViewed) > 0; });
    if (it != pages.end()) representative = static_cast<size_t>(it - pages.begin());
}

void Library::SetArea(Size area)
{
    if (area == area_) return;
    area_ = area;
    for (size_t i = 0; i < plans_.size(); ++i)
        for (size_t page = 0; page < sources_[i].size(); ++page)
            if (sources_[i][page].width) plans_[i].pages[page].decodedBytes = DecodedBytes(Fit(sources_[i][page], area_));
}

void Library::SetSource(size_t index, size_t page, Size source)
{
    if (index >= Count() || page >= sources_[index].size()) return;
    sources_[index][page] = source;
    plans_[index].pages[page].decodedBytes = source.width && area_.width ? DecodedBytes(Fit(source, area_)) : 0;
}

} // namespace iv
