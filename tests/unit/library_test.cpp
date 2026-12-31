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

TEST(LibraryMovesGroups)
{
    const auto move = [](const std::vector<size_t>& indices, size_t before) {
        Library library = Make({"a", "b", "c", "d", "e"});
        for (size_t i = 0; i < 5; ++i) library.SetPages(i, Pages(std::vector<std::string>(i + 1, "x")));
        const size_t landed = library.Move(indices, before);
        const std::string order = Order(library);
        for (size_t i = 0; i < 5; ++i) CHECK_EQ(library.Plans()[i].pages.size(), size_t(order[i] - 'a') + 1); // 計画用の情報も一緒に動く
        CHECK(order[landed] == char('a' + indices.front()));
        return order;
    };
    CHECK_EQ(move({0, 1}, 4), "cdabe");
    CHECK_EQ(move({3, 4}, 0), "deabc");
    CHECK_EQ(move({0, 2, 4}, 3), "baced"); // 離れていても、今の順のまま集まる
    CHECK_EQ(move({0, 2}, 5), "bdeac");
    CHECK_EQ(move({0, 2}, 99), "bdeac");
    CHECK_EQ(move({1, 2}, 2), "abcde"); // 自分たちの間なら、動かない
    CHECK_EQ(move({0, 1, 2, 3, 4}, 2), "abcde");
}

TEST(LibraryRemovesGroups)
{
    Library library = Make({"a", "b", "c", "d", "e"});
    library.SetPages(3, Pages({"1", "2"}));
    library.Remove(std::vector<size_t>{0, 2, 4});
    CHECK_EQ(Order(library), "bd");
    CHECK(library.Plans().size() == 2 && library.Plans()[1].pages.size() == 2);
    CHECK_EQ(library.Add("f"), 2u);
    CHECK((library.ManualOrder() == std::vector<size_t>{0, 1, 2}));
    library.Remove(std::vector<size_t>{});
    CHECK_EQ(library.Count(), 3u);
    library.Remove(std::vector<size_t>{0, 1, 2});
    CHECK_EQ(library.Count(), 0u);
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

namespace {

// 名前が示す日時に見たことにして、並べ直す
void Arrange(Library& library, FolderOrder order, const std::string& viewed)
{
    library.Arrange(order, [&viewed](const FolderEntry& entry) {
        const size_t at = viewed.find(entry.path);
        return at == std::string::npos ? 0 : static_cast<uint64_t>(at / 2 + 1); // 2文字ずつが同じ日時
    });
}

} // namespace

TEST(LibraryArrangesByLastViewed)
{
    Library library = Make({"a", "b", "c", "d", "e"});
    library.SetPages(1, Pages({"1", "2"}));
    const uint64_t id = library.At(1).id;
    Arrange(library, FolderOrder::Newest, "dcb "); // b が最も新しい。c と d は同じ日時なので手動の順
    CHECK_EQ(Order(library), "bcdae");
    CHECK(library.At(0).id == id && library.Plans()[0].pages.size() == 2); // 計画用の情報も一緒に動く
    Arrange(library, FolderOrder::Oldest, "dcb ");
    CHECK_EQ(Order(library), "cdbae"); // 見ていないものは、どちらの順でも末尾
    Arrange(library, FolderOrder::Manual, "dcb ");
    CHECK_EQ(Order(library), "abcde");
}

TEST(ManualOrderSurvivesChangesWhileArranged)
{
    Library library = Make({"a", "b", "c", "d"});
    library.Move(3, 0); // dabc
    Arrange(library, FolderOrder::Newest, "a b ");
    CHECK_EQ(Order(library), "badc");
    CHECK_EQ(library.Move(0, 4), 0u); // 手動でない間は動かさない
    CHECK_EQ(library.Move(std::vector<size_t>{1, 2}, 4), 1u);
    CHECK_EQ(Order(library), "badc");
    library.Remove(1);
    CHECK_EQ(library.Add("e"), 3u);
    std::string manual;
    for (const size_t index : library.ManualOrder()) manual += library.At(index).path;
    CHECK_EQ(manual, "dbce");
    Arrange(library, FolderOrder::Manual, "");
    CHECK_EQ(Order(library), "dbce");
    library.Move(0, 4);
    CHECK_EQ(Order(library), "bced");
    Arrange(library, FolderOrder::Newest, "d e ");
    CHECK_EQ(Order(library), "edbc");
    library.Remove(std::vector<size_t>{0, 2}); // 並べ替えている間にまとめて外しても、残りの手動の順は変わらない
    Arrange(library, FolderOrder::Manual, "");
    CHECK_EQ(Order(library), "cd");
}

TEST(HiddenFoldersFollowShownOnes)
{
    Library library = Make({"a", "b", "c", "d"});
    library.SetPages(3, Pages({"1", "2"}));
    const auto filter = [&](FolderOrder order, const std::string& shown) {
        library.Arrange(order, [](const FolderEntry& entry) { return static_cast<uint64_t>(entry.path[0]); },
                        [&](const FolderEntry& entry) { return shown.find(entry.path) != std::string::npos; });
    };
    CHECK_EQ(library.Shown(), 4u);
    filter(FolderOrder::Newest, "bd");
    CHECK(Order(library) == "dbca" && library.Shown() == 2 && library.Plans()[0].pages.size() == 2);
    filter(FolderOrder::Manual, "bd");
    CHECK(Order(library) == "bdac" && library.Shown() == 2);
    CHECK_EQ(library.Move(0, 2), 0u); // 隠れているものがある間は動かさない
    CHECK_EQ(Order(library), "bdac");
    CHECK(library.Add("e") == 2 && Order(library) == "bdeac" && library.Shown() == 3); // 見えているものの末尾
    CHECK(library.Plans().size() == 5 && library.Plans()[1].pages.size() == 2 && library.Plans()[2].pages.empty());
    CHECK(library.Add("a") == 3 && library.Shown() == 3);
    library.Remove(std::vector<size_t>{0, 3}); // 見えているものと、隠れているもの
    CHECK(Order(library) == "dec" && library.Shown() == 2);
    filter(FolderOrder::Manual, "");
    CHECK(library.Shown() == 0 && library.Count() == 3);
    CHECK(library.Add("f") == 0 && library.Shown() == 1);
    Arrange(library, FolderOrder::Manual, "");
    CHECK(Order(library) == "cdef" && library.Shown() == 4); // 手動の順は失わない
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
