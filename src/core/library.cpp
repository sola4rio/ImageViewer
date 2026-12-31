#include "core/library.h"

#include <algorithm>

namespace iv {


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
    const auto at = static_cast<std::ptrdiff_t>(shown_);
    entries_.insert(entries_.begin() + at, std::move(entry));
    plans_.emplace(plans_.begin() + at);
    sources_.emplace(sources_.begin() + at);
    return shown_++;
}

size_t Library::Move(const std::vector<size_t>& indices, size_t before)
{
    if (order_ != FolderOrder::Manual || shown_ != Count()) return indices.front();
    std::vector<size_t> order;
    order.reserve(Count());
    const auto rest = [&](size_t from, size_t to) { // 動かさないもの
        for (size_t i = from; i < to; ++i)
            if (!std::ranges::binary_search(indices, i)) order.push_back(i);
    };
    before = std::min(before, Count());
    rest(0, before);
    const size_t landed = order.size();
    order.insert(order.end(), indices.begin(), indices.end());
    rest(before, Count());
    Reorder(order);
    for (size_t i = 0; i < Count(); ++i) entries_[i].manual = i;
    return landed;
}

void Library::Remove(const std::vector<size_t>& indices)
{
    std::vector<size_t> kept, manual(Count(), 1); // manual は、手動の順での新しい位置
    kept.reserve(Count());
    for (size_t i = 0; i < Count(); ++i) {
        if (std::ranges::binary_search(indices, i)) manual[entries_[i].manual] = 0;
        else kept.push_back(i);
    }
    size_t next = 0;
    for (size_t& place : manual) {
        const size_t stays = place;
        place = next;
        next += stays;
    }
    Reorder(kept);
    shown_ -= static_cast<size_t>(std::ranges::lower_bound(indices, shown_) - indices.begin());
    for (FolderEntry& entry : entries_) entry.manual = manual[entry.manual];
}

void Library::Reorder(const std::vector<size_t>& order)
{
    // 途中でメモリが足りなくなっても、3つの並びがずれないようにする
    std::vector<FolderEntry> entries;
    std::vector<PlanFolder> plans;
    std::vector<std::vector<Size>> sources;
    entries.reserve(order.size());
    plans.reserve(order.size());
    sources.reserve(order.size());
    for (const size_t index : order) {
        entries.push_back(std::move(entries_[index]));
        plans.push_back(std::move(plans_[index]));
        sources.push_back(std::move(sources_[index]));
    }
    entries_ = std::move(entries);
    plans_ = std::move(plans);
    sources_ = std::move(sources);
}

void Library::Arrange(FolderOrder order, const std::function<uint64_t(const FolderEntry&)>& viewedAt, const std::function<bool(const FolderEntry&)>& shown)
{
    struct Place {
        bool hidden;
        uint64_t viewedAt;
        size_t manual, index;
    };
    std::vector<Place> places;
    places.reserve(Count());
    for (size_t i = 0; i < Count(); ++i) places.push_back({!shown(entries_[i]), order == FolderOrder::Manual ? 0 : viewedAt(entries_[i]), entries_[i].manual, i});
    std::ranges::sort(places, [order](const Place& a, const Place& b) {
        if (a.hidden != b.hidden) return b.hidden;
        if (a.viewedAt == b.viewedAt) return a.manual < b.manual;
        if (a.viewedAt == 0 || b.viewedAt == 0) return b.viewedAt == 0;
        return order == FolderOrder::Newest ? a.viewedAt > b.viewedAt : a.viewedAt < b.viewedAt;
    });
    std::vector<size_t> indices(Count());
    std::ranges::transform(places, indices.begin(), &Place::index);
    Reorder(indices);
    shown_ = static_cast<size_t>(std::ranges::count(places, false, &Place::hidden));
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
