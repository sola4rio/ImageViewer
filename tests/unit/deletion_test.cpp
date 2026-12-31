#include "core/deletion.h"
#include "test.h"

using namespace iv;

namespace {

using Names = std::vector<std::string>;

PageList Pages(std::vector<PageInfo> pages) { return std::make_shared<const std::vector<PageInfo>>(std::move(pages)); }

Names NamesOf(const std::vector<PageInfo>& pages)
{
    Names names;
    for (const PageInfo& page : pages) names.push_back(page.name);
    return names;
}

} // namespace

TEST(OnlyUnchangedFilesAreTargets)
{
    // 自然順なので、文字コードの順とは違う
    const PageList pages = Pages({{"1.jpg", 10, false, 100}, {"2.jpg", 20, false, 200}, {"10.jpg", 30, false, 300}, {"a.jpg", 40, false, 400}, {"b.jpg", 50, false, 500, true}});
    const DeletionPlan plan = SelectTargets(pages, {{"1.jpg", 10, 100}, {"10.jpg", 30, 301}, {"2.jpg", 21, 200}, {"A.jpg", 40, 400}, {"a.jpg", 40, 400}, {"b.jpg", 50, 500}, {"c.jpg", 1, 1}});
    CHECK(plan.targets == (std::vector<FileMark>{{"1.jpg", 10, 100}, {"a.jpg", 40, 400}}));
    CHECK(plan.changed == (Names{"10.jpg", "2.jpg", "b.jpg"})); // 更新日時、大きさ、リンク
    CHECK(plan.missing == (Names{"A.jpg", "c.jpg"}));
    CHECK(plan.pages == pages && plan.error == LoadError::None);
    const DeletionPlan none = SelectTargets(Pages({}), {{"1.jpg", 10, 100}});
    CHECK(none.targets.empty() && none.missing == Names{"1.jpg"});
}

TEST(DeletionIsSummarizedForConfirmation)
{
    CHECK(Summarize({}) == DeletionSummary{});
    const uint64_t large = 5ull << 30;
    std::vector<DeletionPlan> plans(5);
    plans[0].method = DeleteMethod::Recycle;
    plans[0].targets = {{"1.jpg", large, 1}, {"2.jpg", large, 1}};
    plans[1].targets = {{"1.jpg", 7, 1}};
    plans[1].changed = {"3.jpg"};
    plans[1].missing = {"4.jpg"};
    plans[2].error = LoadError::Unreachable;
    plans[3].error = LoadError::AccessDenied;
    plans[4].cloud = true; // 消すものがなければ、知らせなくてよい
    DeletionSummary expected{2, 1, 2 * large + 7, 1, 2, LoadError::Unreachable, false};
    CHECK(Summarize(plans) == expected && expected.Count() == 3);
    plans[4].method = DeleteMethod::Recycle;
    plans[4].targets = {{"1.jpg", 0, 1}};
    expected.recycled = 3;
    expected.cloud = true;
    CHECK(Summarize(plans) == expected);
}

TEST(PageAfterDeletionIsNextThenPrevious)
{
    const std::vector<PageInfo> pages{{"1"}, {"2"}, {"3"}, {"4"}};
    CHECK_EQ(PageAfterRemoval(pages, 1, {"2"}), "3");
    CHECK_EQ(PageAfterRemoval(pages, 1, {"3", "2"}), "4");
    CHECK_EQ(PageAfterRemoval(pages, 3, {"4"}), "3");
    CHECK_EQ(PageAfterRemoval(pages, 2, {"4", "3", "2"}), "1");
    CHECK_EQ(PageAfterRemoval(pages, 1, {"1"}), "2"); // 残っていれば、そのまま
    CHECK_EQ(PageAfterRemoval(pages, 0, {"1", "2", "3", "4"}), "");
    CHECK_EQ(PageAfterRemoval({}, 0, {"1"}), "");
    CHECK(NamesOf(WithoutPages(pages, {"3", "x", "1"})) == (Names{"2", "4"}));
    CHECK(WithoutPages(pages, {"4", "3", "2", "1"}).empty() && WithoutPages(pages, {}).size() == 4);
}
