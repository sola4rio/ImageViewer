#include "core/copy_plan.h"

#include <algorithm>
#include <numeric>
#include <tuple>

namespace iv {

namespace {

// 消す順番。最後に開いたものは、ほかで足りないときだけ消す
std::vector<size_t> RemovalOrder(const std::vector<CopyUsage>& folders)
{
    std::vector<size_t> order(folders.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::ranges::stable_sort(order, {}, [&](size_t i) { return std::tuple(folders[i].viewing, folders[i].rating, folders[i].accessed); });
    return order;
}

} // namespace

std::vector<CleanupStep> PlanCleanup(const std::vector<CopyUsage>& folders, uint64_t now, uint64_t keepSeconds, uint64_t capacity, int keepRating)
{
    std::vector<CleanupStep> steps;
    uint64_t total = 0;
    const auto expired = [&](const CopyUsage& folder) {
        return folder.accessed < now && now - folder.accessed > keepSeconds && (keepRating == 0 || folder.rating < keepRating);
    };
    const std::vector<size_t> order = RemovalOrder(folders);
    for (const size_t i : order) {
        if (expired(folders[i])) steps.push_back({i});
        else total += folders[i].bytes;
    }
    for (const size_t i : order) {
        if (total <= capacity) break;
        if (expired(folders[i]) || folders[i].bytes == 0) continue;
        const uint64_t bytes = std::min(folders[i].bytes, total - capacity);
        steps.push_back({i, bytes});
        total -= bytes;
    }
    return steps;
}

std::optional<std::vector<CleanupStep>> PlanRoom(const std::vector<CopyUsage>& folders, size_t self, uint64_t need, uint64_t capacity)
{
    if (need > capacity) return std::nullopt;
    uint64_t total = 0;
    for (const CopyUsage& folder : folders) total += folder.bytes;
    const uint64_t room = capacity - need;
    std::vector<CleanupStep> steps;
    for (const size_t i : RemovalOrder(folders)) {
        if (total <= room) break;
        if (i == self || folders[i].viewing || folders[i].bytes == 0) continue;
        if (std::tuple(folders[i].rating, folders[i].accessed) >= std::tuple(folders[self].rating, folders[self].accessed)) continue;
        const uint64_t bytes = std::min(folders[i].bytes, total - room);
        steps.push_back({i, bytes});
        total -= bytes;
    }
    if (total > room) return std::nullopt;
    return steps;
}

} // namespace iv
