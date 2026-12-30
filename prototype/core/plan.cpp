#include "plan.h"

#include <unordered_map>

namespace proto {

Budgets SplitBudget(uint64_t totalBytes)
{
    const uint64_t eighth = totalBytes / 8;
    return {eighth * 2, eighth * 2, eighth * 3};
}

namespace {

class Builder {
public:
    Builder(const std::vector<FolderInfo>& folders, uint64_t worstBytes, uint64_t rawBudget)
        : folders_(folders), worstBytes_(worstBytes), rawLeft_(rawBudget) {}

    uint64_t Cost(uint32_t folder, uint32_t page, bool reduced) const
    {
        const auto& known = folders_[folder].decodedBytes;
        const uint64_t full = page < known.size() && known[page] ? known[page] : worstBytes_;
        return reduced ? (full + 3) / 4 : full;
    }

    // budget が null なら元ファイルだけを対象にする。
    // 展開の枠が足りなかったときだけ false を返す。
    bool Add(uint32_t folder, uint32_t page, uint64_t* budget, bool reduced = false, bool force = false)
    {
        const uint64_t cost = Cost(folder, page, reduced);
        const bool fits = budget && (force || *budget >= cost);
        const uint64_t key = (static_cast<uint64_t>(folder) << 32) | page;

        if (const auto it = seen_.find(key); it != seen_.end()) {
            // 枠が足りず元ファイルだけにしたページも、後から枠が回ってきたら展開する。
            PlanItem& existing = items[it->second];
            if (existing.decode || !budget) return true;
            if (!fits) return false;
            Decode(existing, *budget, cost, reduced);
            return true;
        }

        PlanItem item{folder, page};
        if (fits) Decode(item, *budget, cost, reduced);
        const uint64_t raw = folders_[folder].rawBytes[page];
        if (rawLeft_ >= raw) {
            item.keepRaw = true;
            rawLeft_ -= raw;
        }
        if (item.decode || item.keepRaw) {
            seen_.emplace(key, items.size());
            items.push_back(item);
        }
        return fits || !budget;
    }

    std::vector<PlanItem> items;

private:
    static void Decode(PlanItem& item, uint64_t& budget, uint64_t cost, bool reduced)
    {
        item.decode = true;
        item.reduced = reduced;
        budget -= budget < cost ? budget : cost;
    }

    const std::vector<FolderInfo>& folders_;
    uint64_t worstBytes_;
    uint64_t rawLeft_;
    std::unordered_map<uint64_t, size_t> seen_; // 値は items の番号
};

// center から近い順に、[0, count) の番号を列挙する。同じ距離なら direction の側が先。
template <class F>
void ForEachNearest(uint32_t count, uint32_t center, int direction, uint32_t maxDistance, F&& visit)
{
    const int64_t sign = direction < 0 ? -1 : 1;
    for (int64_t d = 1; d < count && d <= maxDistance; ++d) {
        for (const int64_t index : {center + sign * d, center - sign * d}) {
            if (index >= 0 && index < count) visit(static_cast<uint32_t>(index));
        }
    }
}

uint32_t RepresentativeOf(const FolderInfo& folder)
{
    return folder.representative < folder.rawBytes.size() ? folder.representative : 0;
}

} // namespace

std::vector<PlanItem> BuildPlan(const std::vector<FolderInfo>& folders, const Position& position,
                                uint64_t decodedBytesPerPage, const Budgets& budgets)
{
    if (position.folder >= folders.size()) return {};
    const auto folderCount = static_cast<uint32_t>(folders.size());
    const uint32_t here = position.folder;
    const auto pageCount = static_cast<uint32_t>(folders[here].rawBytes.size());

    Builder builder(folders, decodedBytesPerPage, budgets.raw);
    uint64_t current = budgets.currentDecoded;
    uint64_t representative = budgets.representativeDecoded;
    bool reduced = false;
    bool pooled = false; // 代表画像と表示中のフォルダーの枠を合わせた

    const auto addRepresentatives = [&](uint32_t maxDistance, uint64_t& budget) {
        ForEachNearest(folderCount, here, 1, maxDistance, [&](uint32_t folder) {
            if (!folders[folder].rawBytes.empty())
                builder.Add(folder, RepresentativeOf(folders[folder]), &budget, reduced);
        });
    };

    if (position.page < pageCount) {
        uint64_t nearCost = builder.Cost(here, position.page, false);
        ForEachNearest(pageCount, position.page, position.direction, 2,
                       [&](uint32_t page) { nearCost += builder.Cost(here, page, false); });

        if (nearCost <= current) {
            builder.Add(here, position.page, &current, false, true);
            ForEachNearest(pageCount, position.page, position.direction, 2,
                           [&](uint32_t page) { builder.Add(here, page, &current); });
        } else {
            // 枠が少ない: 代表画像の枠も合わせ、進む方向の 2 枚先までを先に割り当てる。
            current += representative;
            representative = 0;
            pooled = true;
            const int64_t step = position.direction < 0 ? -1 : 1;
            std::vector<uint32_t> order;
            for (const int64_t offset : {step, 2 * step, -step}) {
                const int64_t page = int64_t{position.page} + offset;
                if (page >= 0 && page < pageCount) order.push_back(static_cast<uint32_t>(page));
            }
            uint64_t forwardCost = builder.Cost(here, position.page, false);
            for (const uint32_t page : order)
                if ((int64_t{page} - position.page) * step > 0) forwardCost += builder.Cost(here, page, false);
            reduced = forwardCost > current;

            builder.Add(here, position.page, &current, reduced && !position.settled, true);
            for (const uint32_t page : order) builder.Add(here, page, &current, reduced);
            addRepresentatives(1, current);
        }
    }

    addRepresentatives(folderCount, pooled ? current : representative);
    current += representative; // 代表画像用の余りを回す

    if (position.page < pageCount) {
        bool room = true; // 近いページが入らなければ、その先の小さいページも展開しない
        ForEachNearest(pageCount, position.page, position.direction, pageCount, [&](uint32_t page) {
            room = builder.Add(here, page, room ? &current : nullptr, reduced) && room;
        });
    }

    ForEachNearest(folderCount, here, 1, 1, [&](uint32_t folder) {
        const auto count = static_cast<uint32_t>(folders[folder].rawBytes.size());
        if (count == 0) return;
        ForEachNearest(count, RepresentativeOf(folders[folder]), 1, count,
                       [&](uint32_t page) { builder.Add(folder, page, nullptr); });
    });
    return std::move(builder.items);
}

} // namespace proto
