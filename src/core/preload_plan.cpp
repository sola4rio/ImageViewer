#include "core/preload_plan.h"

#include <algorithm>
#include <set>
#include <span>

namespace iv {

namespace {

// center から近い順に [0, count) を訪ねる。同じ距離なら direction の側が先。visit が false を返したら終える。
template <class Visit>
void ForEachNearest(size_t count, size_t center, int direction, size_t maxDistance, Visit&& visit)
{
    for (size_t distance = 1; distance <= maxDistance; ++distance) {
        const bool ahead = distance < count - center, behind = distance <= center;
        if (!ahead && !behind) return;
        for (const bool forward : {direction >= 0, direction < 0}) {
            if (forward ? !ahead : !behind) continue;
            if (!visit(forward ? center + distance : center - distance)) return;
        }
    }
}

class Builder {
public:
    Builder(std::span<const PlanFolder> folders, uint64_t unknownBytes, uint64_t fileBudget)
        : folders_(folders), unknownBytes_(unknownBytes), fileLeft_(fileBudget), positions_(folders.size()) {}

    uint64_t Cost(size_t folder, size_t page, bool reduced) const
    {
        const uint64_t known = folders_[folder].pages[page].decodedBytes;
        const uint64_t full = known ? known : unknownBytes_;
        return reduced ? (full + 3) / 4 : full;
    }

    // 表示中のページ。枠に関係なく入れる。枠が少ないときは、本来の画質でも下げた分だけ数える(上限の例外)。
    void AddCurrent(size_t folder, size_t page, uint64_t& budget, bool reduced, bool countReduced)
    {
        PlanItem& item = Item(folder, page);
        item.decode = true;
        item.reduced = reduced;
        budget -= std::min(budget, Cost(folder, page, countReduced));
        // PDF は、枠を超えても残す。手放すと、1ページめくるたびに全体を読み直すことになる
        if (folders_[folder].pages[page].sharedWith != PlanPage::kOwnFile) fileLeft_ = std::max(fileLeft_, FileCost(folder, page));
        KeepFile(item);
    }

    // 展開の枠が足りなければ false。その場合も、元ファイルは枠があれば残す。
    bool Add(size_t folder, size_t page, uint64_t& budget, bool reduced)
    {
        const uint64_t cost = Cost(folder, page, reduced);
        const size_t existing = Position(folder, page);
        if (existing != kNone && items[existing].decode) return true;
        if (budget < cost) {
            AddFile(folder, page);
            return false;
        }
        PlanItem& item = Item(folder, page);
        item.decode = true;
        item.reduced = reduced;
        budget -= cost;
        KeepFile(item);
        return true;
    }

    // 元ファイルだけを残す。枠が足りなければ false
    bool AddFile(size_t folder, size_t page)
    {
        if (Position(folder, page) == kNone && fileLeft_ < FileCost(folder, page)) return false;
        KeepFile(Item(folder, page));
        return true;
    }

    bool AddRepresentative(size_t folder, uint64_t& budget, bool reduced)
    {
        const size_t count = folders_[folder].pages.size();
        return count == 0 || Add(folder, Representative(folder), budget, reduced);
    }

    // ページが1つ以上あること
    size_t Representative(size_t folder) const { return std::min(folders_[folder].representative, folders_[folder].pages.size() - 1); }

    // 隣のフォルダーの残り。元ファイルだけを、代表画像に近い順に残す
    void AddNeighborFiles(size_t here)
    {
        ForEachNearest(folders_.size(), here, 1, 1, [&](size_t folder) {
            const std::vector<PlanPage>& pages = folders_[folder].pages;
            if (pages.empty()) return true;
            ForEachNearest(pages.size(), Representative(folder), 1, pages.size(), [&](size_t p) {
                return (pages[p].notDownloaded || AddFile(folder, p)) && !Full();
            });
            return !Full();
        });
    }

    bool Full() const { return items.size() >= kMaxPlanItems; }

    std::vector<PlanItem> items;

private:
    static constexpr size_t kNone = SIZE_MAX;

    size_t Position(size_t folder, size_t page) const { return positions_[folder].empty() ? kNone : positions_[folder][page]; }

    PlanItem& Item(size_t folder, size_t page)
    {
        std::vector<size_t>& positions = positions_[folder];
        if (positions.empty()) positions.assign(folders_[folder].pages.size(), kNone);
        if (positions[page] == kNone) {
            positions[page] = items.size();
            items.push_back({folder, page});
        }
        return items[positions[page]];
    }

    void KeepFile(PlanItem& item)
    {
        const uint64_t bytes = FileCost(item.folder, item.page);
        if (item.keepFile || fileLeft_ < bytes) return;
        item.keepFile = true;
        fileLeft_ -= bytes;
        if (const size_t shared = folders_[item.folder].pages[item.page].sharedWith; shared != PlanPage::kOwnFile) sharedFiles_.emplace(item.folder, shared);
    }

    // 元ファイルを残すために、新しく要る大きさ
    uint64_t FileCost(size_t folder, size_t page) const
    {
        const PlanPage& p = folders_[folder].pages[page];
        return p.sharedWith != PlanPage::kOwnFile && sharedFiles_.contains({folder, p.sharedWith}) ? 0 : p.fileBytes;
    }

    const std::span<const PlanFolder> folders_;
    uint64_t unknownBytes_;
    uint64_t fileLeft_;
    std::vector<std::vector<size_t>> positions_; // items の番号。使うフォルダーだけ確保する
    std::set<std::pair<size_t, size_t>> sharedFiles_; // 残すことにした PDF。フォルダーと、最初のページ
};

} // namespace

PlanBudget SplitBudget(uint64_t limit)
{
    const uint64_t eighth = limit / 8;
    return {eighth * 2, eighth * 2, eighth * 3};
}

Plan BuildPlan(const std::vector<PlanFolder>& all, const PlanPosition& position, uint64_t unknownBytes,
               const PlanBudget& budget, bool keepReduced, size_t shown)
{
    const std::span folders = std::span(all).first(std::min(shown, all.size()));
    if (position.folder >= folders.size()) return {};
    if (folders[position.folder].pages.empty()) {
        // 読み込み中かエラーのフォルダー。隣へすぐ移れるように、代表画像だけを用意する
        Builder builder(folders, unknownBytes, budget.file);
        uint64_t left = budget.representative + budget.current;
        ForEachNearest(folders.size(), position.folder, 1, folders.size(), [&](size_t folder) {
            builder.AddRepresentative(folder, left, false);
            return !builder.Full();
        });
        if (!builder.Full()) builder.AddNeighborFiles(position.folder);
        return {std::move(builder.items)};
    }
    if (position.page >= folders[position.folder].pages.size()) return {};
    const size_t here = position.folder, page = position.page;
    const std::vector<PlanPage>& pages = folders[here].pages;
    Builder builder(folders, unknownBytes, budget.file);
    uint64_t current = budget.current, representative = budget.representative;

    const auto addRepresentatives = [&](size_t maxDistance, uint64_t& left, bool reduced) {
        ForEachNearest(folders.size(), here, 1, maxDistance, [&](size_t folder) {
            builder.AddRepresentative(folder, left, reduced);
            return !builder.Full();
        });
    };

    uint64_t nearCost = builder.Cost(here, page, false);
    ForEachNearest(pages.size(), page, position.direction, 2, [&](size_t p) {
        nearCost += builder.Cost(here, p, false);
        return true;
    });

    bool reduced = false;
    if (nearCost <= current && !keepReduced) {
        builder.AddCurrent(here, page, current, false, false);
        ForEachNearest(pages.size(), page, position.direction, 2, [&](size_t p) { return builder.Add(here, p, current, false); });
    } else {
        // 枠が少ない。代表画像の枠も合わせ、進む方向の2枚先までを先に割り当てる。
        current += representative;
        representative = 0;
        std::vector<size_t> forward, back;
        ForEachNearest(pages.size(), page, position.direction, 2, [&](size_t p) {
            ((p > page) == (position.direction >= 0) ? forward : back).push_back(p);
            return true;
        });
        uint64_t forwardCost = builder.Cost(here, page, false);
        for (const size_t p : forward) forwardCost += builder.Cost(here, p, false);
        reduced = keepReduced || forwardCost > current;

        builder.AddCurrent(here, page, current, reduced && !position.settled, reduced);
        bool room = true;
        for (const size_t p : forward) room = room && builder.Add(here, p, current, reduced);
        if (room && !back.empty()) builder.Add(here, back.front(), current, reduced);
        addRepresentatives(1, current, reduced);
    }
    addRepresentatives(folders.size(), representative ? representative : current, reduced);
    // 未ダウンロードのファイルは、近い順の対象から外すので、代表画像だけをここで加える。
    const size_t own = builder.Representative(here);
    if (!reduced && pages[own].notDownloaded) builder.Add(here, own, representative ? representative : current, false);
    current += representative; // 代表画像用の余りを回す

    bool decodeRoom = true, fileRoom = true; // 近いページが入らなければ、その先は展開しない
    ForEachNearest(pages.size(), page, position.direction, pages.size(), [&](size_t p) {
        if (pages[p].notDownloaded) return !builder.Full(); // 前後2枚は追加済み
        if (decodeRoom) decodeRoom = builder.Add(here, p, current, reduced);
        else fileRoom = builder.AddFile(here, p);
        return (decodeRoom || fileRoom) && !builder.Full();
    });

    if (!builder.Full()) builder.AddNeighborFiles(here);
    return {std::move(builder.items), true, reduced};
}

Plan BuildListPlan(const std::vector<PlanFolder>& all, const ListPosition& position, uint64_t unknownBytes, const PlanBudget& budget, size_t shown)
{
    const std::span folders = std::span(all).first(std::min(shown, all.size()));
    if (folders.empty()) return {};
    Builder builder(folders, unknownBytes, budget.file);
    uint64_t left = budget.representative + budget.current;
    const size_t first = std::min(position.first, folders.size() - 1);
    const size_t end = first + std::min(position.count, folders.size() - first);

    // 見えているタイルが収まらなければ、画質を下げて全部用意する。タイルは小さいので、半分の大きさでも足りる
    uint64_t visible = 0;
    for (size_t folder = first; folder < end; ++folder)
        if (!folders[folder].pages.empty()) visible += builder.Cost(folder, builder.Representative(folder), false);
    const bool reduced = visible > left;

    for (size_t folder = first; folder < end && !builder.Full(); ++folder) builder.AddRepresentative(folder, left, reduced);
    if (position.selected < folders.size() && !folders[position.selected].pages.empty()) {
        // 開いてすぐめくれるようにする
        const size_t selected = position.selected, page = builder.Representative(selected);
        if (!builder.Full() && builder.AddRepresentative(selected, left, reduced))
            ForEachNearest(folders[selected].pages.size(), page, 1, 2, [&](size_t p) { return builder.Add(selected, p, left, reduced); });
    }
    // 見えている範囲から、下、上の順に広げる
    for (size_t distance = 0; !builder.Full(); ++distance) {
        const bool below = distance < folders.size() - end, above = distance < first;
        if (!below && !above) break;
        if (below) builder.AddRepresentative(end + distance, left, reduced);
        if (above && !builder.Full()) builder.AddRepresentative(first - 1 - distance, left, reduced);
    }
    return {std::move(builder.items), false, reduced};
}

} // namespace iv
