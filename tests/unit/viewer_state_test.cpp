#include "core/viewer_state.h"
#include "test.h"

using namespace iv;

namespace {
PageList Pages(const std::vector<std::string>& names)
{
    std::vector<PageInfo> pages;
    for (const std::string& name : names) pages.push_back({name});
    return std::make_shared<const std::vector<PageInfo>>(std::move(pages));
}

ViewerState Opened(const std::vector<std::string>& pages)
{
    ViewerState s;
    CHECK(s.FinishOpen(s.BeginOpen("C:\\photos"), LoadError::None, Pages(pages)));
    return s;
}
} // namespace

TEST(OpenThenShowFirstPage)
{
    ViewerState s;
    CHECK(s.CurrentScreen() == Screen::Welcome);
    CHECK_EQ(s.PageName(), "");
    const uint64_t open = s.BeginOpen("C:\\photos");
    CHECK(s.CurrentScreen() == Screen::Loading);
    CHECK(s.FinishOpen(open, LoadError::None, Pages({"1.jpg", "2.jpg"})));
    CHECK(s.CurrentScreen() == Screen::Loading);
    CHECK_EQ(s.PageName(), "1.jpg");
    CHECK(s.FinishPage(s.BeginPage(), LoadError::None));
    CHECK(s.CurrentScreen() == Screen::Page);
}

TEST(OpenFailures)
{
    ViewerState s;
    CHECK(s.FinishOpen(s.BeginOpen("X:\\none"), LoadError::NotFound, {}));
    CHECK(s.CurrentScreen() == Screen::Error && s.Error() == LoadError::NotFound);
    CHECK(!s.MoveBy(1));

    CHECK(s.FinishOpen(s.BeginOpen("C:\\empty"), LoadError::None, Pages({})));
    CHECK(s.CurrentScreen() == Screen::Error && s.Error() == LoadError::NoImages);

    CHECK(s.FinishOpen(s.BeginOpen("C:\\photos"), LoadError::None, Pages({"1.jpg"}))); // 失敗の後も開ける
    CHECK(s.CurrentScreen() == Screen::Loading && s.Error() == LoadError::None);
}

TEST(StaleResultsAreIgnored)
{
    ViewerState s = Opened({"1.jpg", "2.jpg"});
    const uint64_t first = s.BeginPage();
    CHECK(s.MoveBy(1));
    CHECK(!s.FinishPage(first, LoadError::None)); // 次の要求を出す前でも受け付けない
    const uint64_t second = s.BeginPage();
    CHECK(!s.FinishPage(first, LoadError::None));
    CHECK(s.CurrentScreen() == Screen::Loading);
    CHECK(s.FinishPage(second, LoadError::None));

    const uint64_t third = s.BeginPage();
    const uint64_t oldFolder = s.BeginOpen("C:\\a");
    CHECK(!s.FinishPage(third, LoadError::None));
    const uint64_t newFolder = s.BeginOpen("C:\\b");
    CHECK(!s.FinishOpen(oldFolder, LoadError::None, Pages({"old.jpg"})));
    CHECK(s.FinishOpen(newFolder, LoadError::None, Pages({"new.jpg"})));
    CHECK_EQ(s.PageName(), "new.jpg");
    CHECK(!s.FinishOpen(newFolder, LoadError::None, Pages({"twice.jpg"})));
}

TEST(BrokenPageDoesNotBlockOthers)
{
    ViewerState s = Opened({"broken.jpg", "2.jpg"});
    CHECK(s.FinishPage(s.BeginPage(), LoadError::BadImage));
    CHECK(s.CurrentScreen() == Screen::Error && s.Error() == LoadError::BadImage);
    CHECK(s.MoveBy(1));
    CHECK(s.CurrentScreen() == Screen::Loading && s.Error() == LoadError::None);
    CHECK(s.FinishPage(s.BeginPage(), LoadError::None));
    CHECK(s.CurrentScreen() == Screen::Page);
}

TEST(ReloadingForNewSizeKeepsImage)
{
    ViewerState s = Opened({"1.jpg"});
    CHECK(s.FinishPage(s.BeginPage(), LoadError::None));
    const uint64_t resized = s.BeginPage();
    CHECK(s.CurrentScreen() == Screen::Page);
    CHECK(!s.FinishPage(resized, LoadError::Unreachable)); // 差し替えに失敗しても、今の画像を残す
    CHECK(s.CurrentScreen() == Screen::Page && s.Error() == LoadError::None);
}

TEST(MovingAtEndKeepsRequest)
{
    ViewerState s = Opened({"1.jpg"});
    const uint64_t request = s.BeginPage();
    CHECK(!s.MoveBy(1) && !s.MoveBy(-1) && !s.MoveToFirst() && !s.MoveToLast());
    CHECK(s.FinishPage(request, LoadError::None));
}

TEST(DirectionFollowsLastMove)
{
    ViewerState s = Opened({"1.jpg", "2.jpg", "3.jpg"});
    CHECK_EQ(s.Direction(), 1);
    CHECK(s.MoveToLast());
    CHECK_EQ(s.Direction(), 1);
    CHECK(s.MoveBy(-1));
    CHECK_EQ(s.Direction(), -1);
    CHECK(s.MoveBy(1) && !s.MoveBy(1));
    CHECK_EQ(s.Direction(), 1);
    CHECK(s.FinishOpen(s.BeginOpen("C:\\b"), LoadError::None, Pages({"1.jpg"})));
    CHECK_EQ(s.Direction(), 1);
}
TEST(OpenStartsAtGivenPage)
{
    ViewerState s;
    CHECK(s.FinishOpen(s.BeginOpen("C:\\a"), LoadError::None, Pages({"1.jpg", "2.jpg", "3.jpg"}), 2));
    CHECK_EQ(s.PageName(), "3.jpg");
    CHECK_EQ(s.Direction(), 1);
    CHECK(s.FinishOpen(s.BeginOpen("C:\\b"), LoadError::None, Pages({"1.jpg"}), 9)); // 範囲外なら最初
    CHECK_EQ(s.PageName(), "1.jpg");
}

TEST(CloseReturnsToWelcome)
{
    ViewerState s = Opened({"1.jpg"});
    const uint64_t page = s.BeginPage();
    s.Close();
    CHECK(s.CurrentScreen() == Screen::Welcome && s.PageName().empty() && s.Position().Count() == 0);
    CHECK(!s.FinishPage(page, LoadError::None));
}
TEST(RefreshKeepsTheShownPage)
{
    const auto list = [](std::vector<std::string> names) {
        std::vector<PageInfo> pages;
        for (std::string& name : names) pages.push_back({std::move(name)});
        return std::make_shared<const std::vector<PageInfo>>(std::move(pages));
    };
    ViewerState state;
    state.FinishOpen(state.BeginOpen("a"), LoadError::None, list({"1", "2"}), 1);
    state.FinishPage(state.BeginPage(), LoadError::None);
    state.Refresh(list({"0", "1", "2"}), 2, true);
    CHECK(state.CurrentScreen() == Screen::Page && state.PageName() == "2" && state.Position().Count() == 3);
    state.Refresh(list({"0", "3"}), 1, false);
    CHECK(state.CurrentScreen() == Screen::Loading && state.PageName() == "3");
    state.FinishPage(state.BeginPage(), LoadError::Unreachable);
    state.Refresh(list({"0", "3"}), 1, true); // 失敗したページは、同じでも読み直す
    CHECK(state.CurrentScreen() == Screen::Loading && state.Error() == LoadError::None);
}
