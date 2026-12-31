#include "core/deletion.h"

#include <algorithm>
#include <iterator>
#include <string_view>

namespace iv {

namespace {

// 名前が含まれるかを、続けて調べる
class NameSet {
public:
    explicit NameSet(const std::vector<std::string>& names) : names_(names.begin(), names.end()) { std::ranges::sort(names_); }
    bool Contains(std::string_view name) const { return std::ranges::binary_search(names_, name); }

private:
    std::vector<std::string_view> names_;
};

} // namespace

DeletionPlan SelectTargets(PageList pages, const std::vector<FileMark>& marks)
{
    DeletionPlan plan;
    std::vector<const PageInfo*> sorted;
    sorted.reserve(pages->size());
    for (const PageInfo& page : *pages) sorted.push_back(&page);
    const auto name = [](const PageInfo* page) -> std::string_view { return page->name; };
    std::ranges::sort(sorted, {}, name);
    for (const FileMark& mark : marks) {
        const auto it = std::ranges::lower_bound(sorted, std::string_view(mark.name), {}, name);
        if (it == sorted.end() || (*it)->name != mark.name) plan.missing.push_back(mark.name);
        else if ((*it)->bytes != mark.bytes || (*it)->modified != mark.modified || (*it)->link) plan.changed.push_back(mark.name);
        else plan.targets.push_back(mark);
    }
    plan.pages = std::move(pages);
    return plan;
}

DeletionSummary Summarize(const std::vector<DeletionPlan>& plans)
{
    DeletionSummary summary;
    for (const DeletionPlan& plan : plans) {
        if (plan.error != LoadError::None) {
            if (summary.unreachable++ == 0) summary.error = plan.error;
            continue;
        }
        (plan.method == DeleteMethod::Recycle ? summary.recycled : summary.permanent) += plan.targets.size();
        for (const FileMark& mark : plan.targets) summary.bytes += mark.bytes;
        summary.changed += plan.changed.size();
        summary.cloud |= plan.cloud && !plan.targets.empty();
    }
    return summary;
}

std::vector<PageInfo> WithoutPages(const std::vector<PageInfo>& pages, const std::vector<std::string>& names)
{
    const NameSet removed(names);
    std::vector<PageInfo> rest;
    rest.reserve(pages.size());
    std::ranges::copy_if(pages, std::back_inserter(rest), [&](const PageInfo& page) { return !removed.Contains(page.name); });
    return rest;
}

std::string PageAfterRemoval(const std::vector<PageInfo>& pages, size_t index, const std::vector<std::string>& names)
{
    const NameSet removed(names);
    for (size_t i = index; i < pages.size(); ++i)
        if (!removed.Contains(pages[i].name)) return PagePosition(pages[i]);
    for (size_t i = std::min(index, pages.size()); i-- > 0;)
        if (!removed.Contains(pages[i].name)) return PagePosition(pages[i]);
    return {};
}

} // namespace iv
