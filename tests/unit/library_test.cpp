#include "core/library.h"
#include "test.h"

#include <algorithm>
#include <cctype>

using namespace iv;

namespace {

std::string Lower(std::string_view text)
{
    std::string lower(text);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower;
}

int Compare(std::string_view a, std::string_view b) { return a.compare(b); }

PageList Pages(const std::vector<std::string>& names)
{
    std::vector<PageInfo> pages;
    for (const std::string& name : names) pages.push_back({name, 100});
    return std::make_shared<const std::vector<PageInfo>>(std::move(pages));
}

Library Make(const std::vector<std::string>& paths)
{
    Library library(Lower, Compare);
    for (const std::string& path : paths) library.Add(path);
    return library;
}

std::string Order(const Library& library)
{
    std::string order;
    for (size_t i = 0; i < library.Count(); ++i) order += library.At(i).path;
    return order;
}

} // namespace

TEST(LibraryAddsAtEndWithoutDuplicates)
{
    Library library = Make({"a", "b"});
    CHECK_EQ(library.Add("c"), 2u);
    CHECK_EQ(library.Add("B"), 1u); // 登録済みなら、その位置
    CHECK_EQ(library.Count(), 3u);
    CHECK(library.At(0).id != library.At(1).id && library.At(0).status == FolderStatus::Reading);
}

TEST(LibraryMovesToEveryPosition)
{
    // before は「移す前の並びで、どのフォルダーの前に入れるか」
    const std::vector<std::vector<std::string>> expected{
        {"abc", "abc", "bac", "bca"},
        {"bac", "abc", "abc", "acb"},
        {"cab", "acb", "abc", "abc"},
    };
    for (size_t from = 0; from < 3; ++from)
        for (size_t before = 0; before <= 3; ++before) {
            Library library = Make({"a", "b", "c"});
            const uint64_t id = library.At(from).id;
            library.SetPages(from, Pages(std::vector<std::string>(from + 1, "x")));
            const size_t landed = library.Move(from, before);
            CHECK_EQ(Order(library), expected[from][before]);
            CHECK(library.At(landed).id == id && library.IndexOf(id) == landed);
            CHECK_EQ(library.Plans()[landed].pages.size(), from + 1); // 計画用の情報も一緒に動く
        }
}

TEST(LibraryRemoves)
{
    Library library = Make({"a", "b", "c"});
    const uint64_t id = library.At(1).id;
    library.Remove(1);
    CHECK_EQ(Order(library), "ac");
    CHECK(!library.IndexOf(id) && library.Plans().size() == 2);
    CHECK_EQ(library.Add("b"), 2u);
    CHECK(library.At(2).id != id); // 番号は使い回さない
}

TEST(RepresentativeFollowsLastViewed)
{
    Library library = Make({"a"});
    library.SetPages(0, Pages({"1", "3", "5"}));
    CHECK_EQ(library.Representative(0), 0u); // まだ見ていなければ最初
    library.SetLastViewed(0, "3");
    CHECK_EQ(library.Representative(0), 1u);
    CHECK_EQ(library.Plans()[0].representative, 1u);
    library.SetPages(0, Pages({"1", "5"})); // なくなったら、次のページ
    CHECK_EQ(library.Representative(0), 1u);
    library.SetLastViewed(0, "9");
    CHECK_EQ(library.Representative(0), 0u); // 次もなければ最初
}

TEST(SavedPositionIsUsedWhenPagesArrive)
{
    Library library(Lower, Compare);
    library.Add("a", "2");
    CHECK_EQ(library.Representative(0), 0u);
    library.SetPages(0, Pages({"1", "2"}));
    CHECK(library.Representative(0) == 1 && library.At(0).status == FolderStatus::Ready);
    library.SetError(0, LoadError::Unreachable);
    CHECK(library.At(0).status == FolderStatus::Failed && library.At(0).error == LoadError::Unreachable);
    CHECK_EQ(library.At(0).lastViewed, "2"); // 失敗しても位置は失わない
}

TEST(LibraryTracksCosts)
{
    Library library = Make({"a", "b"});
    library.SetPages(1, Pages({"1", "2"}));
    library.SetArea({100, 100});
    library.SetSource(1, 1, {400, 200});
    CHECK_EQ(library.Plans()[1].pages[1].decodedBytes, 100u * 50 * 4);
    CHECK_EQ(library.Plans()[1].pages[0].decodedBytes, 0u);
    library.SetArea({200, 200});
    CHECK_EQ(library.Plans()[1].pages[1].decodedBytes, 200u * 100 * 4);
    library.SetSource(1, 9, {1, 1}); // 範囲外は無視する
}

TEST(LibraryKeepsPagesWhenCheckFails)
{
    Library library = Make({"a"});
    library.SetPages(0, Pages({"1", "2"}));
    library.SetCheckResult(0, LoadError::Unreachable);
    CHECK(library.At(0).status == FolderStatus::Ready && library.At(0).pages && library.At(0).error == LoadError::Unreachable);
    library.SetPages(0, Pages({"1"}));
    CHECK(library.At(0).error == LoadError::None);
}

TEST(LibraryUpdateKeepsKnownSizes)
{
    Library library = Make({"a"});
    library.SetArea({100, 100});
    library.SetPages(0, Pages({"1", "3", "5"}));
    library.SetLastViewed(0, "3");
    for (size_t page = 0; page < 3; ++page) library.SetSource(0, page, {400, 200});
    const PageList next = Pages({"0", "1", "5"});
    library.UpdatePages(0, next, CompareFolders(*library.At(0).pages, *next));
    CHECK_EQ(library.Representative(0), 2u); // 見ていたページがなくなったら、次のページ
    CHECK(library.Plans()[0].pages[0].decodedBytes == 0 && library.Plans()[0].pages[1].decodedBytes > 0 && library.Plans()[0].pages[2].decodedBytes > 0);
}
