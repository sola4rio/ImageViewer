#include "core/preload_plan.h"
#include "test.h"

#include <algorithm>

using namespace iv;

namespace {

constexpr uint64_t kMb = 1 << 20;
constexpr uint64_t kPage = 8 * kMb; // 展開後の大きさ

PlanFolder Folder(size_t pages, uint64_t decoded = kPage)
{
    return {std::vector<PlanPage>(pages, PlanPage{kMb, decoded}), 0};
}

const PlanItem* Find(const Plan& plan, size_t folder, size_t page)
{
    const auto it = std::ranges::find_if(plan.items, [&](const PlanItem& i) { return i.folder == folder && i.page == page; });
    return it == plan.items.end() ? nullptr : &*it;
}

bool Decodes(const Plan& plan, size_t page, size_t folder = 0)
{
    const PlanItem* item = Find(plan, folder, page);
    return item && item->decode;
}

std::vector<size_t> Pages(const Plan& plan, size_t count)
{
    std::vector<size_t> pages;
    for (size_t i = 0; i < std::min(count, plan.items.size()); ++i) pages.push_back(plan.items[i].page);
    return pages;
}

const PlanBudget kPlenty{1000 * kMb, 1000 * kMb, 1000 * kMb};

} // namespace

TEST(BudgetIsSplitByRatio)
{
    const PlanBudget b = SplitBudget(4096 * kMb);
    CHECK_EQ(b.representative, 1024 * kMb);
    CHECK_EQ(b.current, 1024 * kMb);
    CHECK_EQ(b.file, 1536 * kMb);
}

TEST(PlanOrdersNearestPagesInDirection)
{
    CHECK(Pages(BuildPlan({Folder(20)}, {0, 10, 1}, kPage, kPlenty), 7) == (std::vector<size_t>{10, 11, 9, 12, 8, 13, 7}));
    CHECK(Pages(BuildPlan({Folder(20)}, {0, 10, -1}, kPage, kPlenty), 7) == (std::vector<size_t>{10, 9, 11, 8, 12, 7, 13}));
    CHECK_EQ(BuildPlan({Folder(20)}, {0, 10, 1}, kPage, kPlenty).items.size(), 20u);
}

TEST(PlanFollowsFolderPriority)
{
    // 表示中と前後2枚、隣の代表画像、ほかの代表画像、表示中の残り、隣の残り
    std::vector<PlanFolder> folders(4, Folder(6));
    folders[2].representative = 3;
    const Plan plan = BuildPlan(folders, {1, 0, 1}, kPage, kPlenty);
    const std::vector<std::pair<size_t, size_t>> expected{{1, 0}, {1, 1}, {1, 2}, {2, 3}, {0, 0}, {3, 0}, {1, 3}, {1, 4}, {1, 5}, {2, 4}};
    CHECK(plan.items.size() >= expected.size());
    for (size_t i = 0; i < std::min(expected.size(), plan.items.size()); ++i)
        CHECK(plan.items[i].folder == expected[i].first && plan.items[i].page == expected[i].second);
    CHECK(!Decodes(plan, 4, 2)); // 隣のフォルダーの残りは、元ファイルだけ
    CHECK(Find(plan, 3, 1) == nullptr); // 隣でないフォルダーは、代表画像だけ
}

TEST(PlanEdges)
{
    CHECK(BuildPlan({}, {}, kPage, kPlenty).items.empty());
    CHECK(BuildPlan({Folder(0)}, {}, kPage, kPlenty).items.empty());
    CHECK(BuildPlan({Folder(3)}, {0, 3}, kPage, kPlenty).items.empty());
    CHECK_EQ(BuildPlan({Folder(1)}, {}, kPage, kPlenty).items.size(), 1u);
    CHECK(Pages(BuildPlan({Folder(3)}, {0, 2, 1}, kPage, kPlenty), 9) == (std::vector<size_t>{2, 1, 0}));
}

TEST(CurrentPageIsAlwaysPlanned)
{
    const Plan plan = BuildPlan({Folder(10)}, {0, 5, 1}, kPage, {});
    CHECK_EQ(plan.items.size(), 1u);
    CHECK(Decodes(plan, 5));
    CHECK(!plan.items.empty() && !plan.items[0].reduced); // 止まっているので本来の画質
}

TEST(ScarceBudgetPrefersForwardPages)
{
    // 合わせて3枚分: 表示中と、進む方向の2枚
    const Plan forward = BuildPlan({Folder(20)}, {0, 10, 1}, kPage, {kPage, 2 * kPage, 100 * kMb});
    CHECK(Decodes(forward, 10) && Decodes(forward, 11) && Decodes(forward, 12) && !Decodes(forward, 9) && !forward.reduced);
    const Plan back = BuildPlan({Folder(20)}, {0, 10, -1}, kPage, {kPage, 2 * kPage, 100 * kMb});
    CHECK(Decodes(back, 9) && Decodes(back, 8) && !Decodes(back, 11));
}

TEST(QualityIsReducedWhenForwardPagesDoNotFit)
{
    const PlanBudget tight{0, 2 * kPage, 100 * kMb};
    const Plan moving = BuildPlan({Folder(20)}, {0, 10, 1, false}, kPage, tight);
    CHECK(moving.reduced);
    for (const size_t page : {10, 11, 12, 9}) CHECK(Decodes(moving, page) && Find(moving, 0, page)->reduced);
    const Plan settled = BuildPlan({Folder(20)}, {0, 10, 1, true}, kPage, tight);
    CHECK(Decodes(settled, 10) && !Find(settled, 0, 10)->reduced);
    CHECK(Decodes(settled, 11) && Find(settled, 0, 11)->reduced);
}

TEST(ReducedQualityIsKeptUntilSettled)
{
    // 小さい画像の所まで進んで枠が足りても、止まるまでは下げたままにする
    const Plan kept = BuildPlan({Folder(20)}, {0, 10, 1, false}, kPage, kPlenty, true);
    CHECK(kept.reduced && Decodes(kept, 11) && Find(kept, 0, 11)->reduced);
    const Plan restored = BuildPlan({Folder(20)}, {0, 10, 1, true}, kPage, kPlenty, false);
    CHECK(!restored.reduced && !Find(restored, 0, 11)->reduced);
}

TEST(NearPagesAreNotSkipped)
{
    // 試作の不具合: 2枚先を飛ばして3枚先を展開していた。小さい画像が先にあっても、近い順に埋める
    PlanFolder folder = Folder(20);
    for (size_t page = 13; page < 20; ++page) folder.pages[page].decodedBytes = kMb;
    for (uint64_t pages = 1; pages <= 12; ++pages) {
        const Plan plan = BuildPlan({folder}, {0, 10, 1}, kPage, {pages * kPage / 2, pages * kPage / 2, 100 * kMb});
        for (size_t page = 12; page < 20; ++page)
            if (Decodes(plan, page)) CHECK(Decodes(plan, page - 1));
    }
}

TEST(UnknownSizesUseEstimate)
{
    const PlanBudget ten{0, 10 * kPage, 100 * kMb};
    const auto count = [](const Plan& plan) { return std::ranges::count_if(plan.items, &PlanItem::decode); };
    CHECK_EQ(count(BuildPlan({Folder(100, 0)}, {0, 50}, kPage, ten)), 10);
    CHECK_EQ(count(BuildPlan({Folder(100, kPage / 4)}, {0, 50}, kPage, ten)), 40);
}

TEST(NotDownloadedFilesAreReadOnlyNearby)
{
    PlanFolder folder = Folder(20);
    for (PlanPage& page : folder.pages) page.notDownloaded = true;
    auto pages = Pages(BuildPlan({folder}, {0, 10, 1}, kPage, kPlenty), 100);
    std::ranges::sort(pages);
    CHECK(pages == (std::vector<size_t>{0, 8, 9, 10, 11, 12})); // 0 は代表画像
    folder.pages[15].notDownloaded = false;
    CHECK(Decodes(BuildPlan({folder}, {0, 10, 1}, kPage, kPlenty), 15));
}

TEST(PlanStaysSmallForHugeFolders)
{
    const Plan plan = BuildPlan({PlanFolder{std::vector<PlanPage>(100000, PlanPage{600, 12288})}}, {0, 50000}, kPage, kPlenty);
    CHECK_EQ(plan.items.size(), kMaxPlanItems);
}

TEST(FolderWithoutPagesPlansRepresentatives)
{
    // 読み込み中やエラーのフォルダーを表示している間も、隣へすぐ移れるようにする
    std::vector<PlanFolder> folders(4, Folder(6));
    folders[1] = Folder(0);
    folders[2].representative = 3;
    const Plan plan = BuildPlan(folders, {1, 0, 1}, kPage, kPlenty);
    CHECK(!plan.hasCurrent);
    CHECK(Pages(plan, 3) == (std::vector<size_t>{3, 0, 0}));
    CHECK(Decodes(plan, 3, 2) && Decodes(plan, 0, 0) && Decodes(plan, 0, 3));
    CHECK(BuildPlan({Folder(3)}, {0, 0}, kPage, kPlenty).hasCurrent);
}

TEST(ListPlanStartsWithVisibleTiles)
{
    std::vector<PlanFolder> folders(10, Folder(6));
    folders[5].representative = 2;
    const Plan plan = BuildListPlan(folders, {4, 3, 5}, kPage, kPlenty);
    CHECK(!plan.hasCurrent);
    const std::vector<std::pair<size_t, size_t>> expected{{4, 0}, {5, 2}, {6, 0}, {5, 3}, {5, 1}, {5, 4}, {5, 0}, {7, 0}, {3, 0}};
    CHECK(plan.items.size() >= expected.size());
    for (size_t i = 0; i < std::min(expected.size(), plan.items.size()); ++i)
        CHECK(plan.items[i].folder == expected[i].first && plan.items[i].page == expected[i].second);
    for (size_t folder = 0; folder < 10; ++folder) CHECK(Decodes(plan, folders[folder].representative, folder));
}

// 見えているタイルが「読み込み中」のまま残らないように、枠が足りなければ画質を下げて全部用意する
TEST(ListPlanReducesVisibleTilesWhenTight)
{
    const std::vector<PlanFolder> folders(20, Folder(3));
    const Plan tight = BuildListPlan(folders, {4, 8, 4}, kPage, {kPage, kPage, 100 * kMb});
    for (size_t folder = 4; folder < 12; ++folder) CHECK(Decodes(tight, 0, folder));
    CHECK(std::ranges::all_of(tight.items, [](const PlanItem& item) { return !item.decode || item.reduced; }));
    const Plan enough = BuildListPlan(folders, {4, 8, 4}, kPage, {4 * kPage, 4 * kPage, 100 * kMb});
    CHECK(std::ranges::none_of(enough.items, &PlanItem::reduced));
}

TEST(ListPlanEdges)
{
    CHECK(BuildListPlan({}, {}, kPage, kPlenty).items.empty());
    CHECK(BuildListPlan({Folder(0), Folder(0)}, {0, 2, 1}, kPage, kPlenty).items.empty());
    CHECK_EQ(BuildListPlan({Folder(1)}, {5, 9, 7}, kPage, kPlenty).items.size(), 1u);
    // 枠が2枚分なら、見えている2件だけを展開する
    const Plan tight = BuildListPlan(std::vector<PlanFolder>(9, Folder(3)), {3, 2, 3}, kPage, {kPage, kPage, 100 * kMb});
    CHECK_EQ(std::ranges::count_if(tight.items, &PlanItem::decode), 2);
    CHECK(Decodes(tight, 0, 3) && Decodes(tight, 0, 4));
}

TEST(HiddenFoldersAreNotPlanned)
{
    const std::vector<PlanFolder> folders{Folder(3), Folder(3), Folder(3), Folder(3)};
    const auto within = [](const Plan& plan) {
        return !plan.items.empty() && std::ranges::all_of(plan.items, [](const auto& item) { return item.folder < 2; });
    };
    CHECK(within(BuildPlan(folders, {1, 0, 1}, kPage, kPlenty, false, 2)));
    CHECK(within(BuildListPlan(folders, {0, 4, 0}, kPage, kPlenty, 2)));
    CHECK(BuildListPlan(folders, {0, 0, 0}, kPage, kPlenty, 0).items.empty());
}

namespace {
// 30MB の PDF が1つ
PlanFolder PdfFolder(size_t pages)
{
    return {std::vector<PlanPage>(pages, PlanPage{30 * kMb, kPage, false, 0}), 0};
}
} // namespace

TEST(SharedFileIsCountedOnce)
{
    // 元ファイルの枠は1つ分。それでも全ページを残せる
    const Plan plan = BuildPlan({PdfFolder(20)}, {0, 0, 1}, kPage, {1000 * kMb, 1000 * kMb, 30 * kMb});
    CHECK_EQ(plan.items.size(), 20u);
    CHECK(std::ranges::all_of(plan.items, &PlanItem::keepFile));
    // 隣の PDF の分は、もうない
    const Plan two = BuildPlan({PdfFolder(3), PdfFolder(3)}, {0, 0, 1}, kPage, {1000 * kMb, 1000 * kMb, 59 * kMb});
    CHECK(Find(two, 0, 2)->keepFile && !Find(two, 1, 0)->keepFile && Find(two, 1, 1) == nullptr);
}

TEST(CurrentPdfIsKeptBeyondBudget)
{
    const Plan plan = BuildPlan({PdfFolder(5)}, {0, 2, 1}, kPage, {1000 * kMb, 1000 * kMb, 10 * kMb});
    CHECK_EQ(plan.items.size(), 5u);
    CHECK(std::ranges::all_of(plan.items, &PlanItem::keepFile));
}
