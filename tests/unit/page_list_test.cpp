#include "core/image_format.h"
#include "core/page_list.h"
#include "test.h"

using namespace iv;

namespace {
int ByLength(std::string_view a, std::string_view b)
{
    return a.size() == b.size() ? 0 : (a.size() < b.size() ? -1 : 1);
}
std::vector<std::string> Names(const std::vector<PageInfo>& pages)
{
    std::vector<std::string> names;
    for (const PageInfo& page : pages) names.push_back(page.name);
    return names;
}
} // namespace

TEST(SupportedFormats)
{
    for (const char* name : {"a.jpg", "a.JPG", "a.jpeg", "a.jpe", "a.jfif", "a.png", "a.PnG", "a.bmp", "a.dib", "a.gif", "a.tif",
                             "a.tiff", "a.b.jpg", ".jpg", "\xE8\xA1\xA8.jpg"})
        CHECK(IsSupportedImage(name));
    for (const char* name : {"", "jpg", "a.", "a", "a.txt", "a.jpg.txt", "a.jpgx", "a.pdf", "Thumbs.db", "a.jpg "})
        CHECK(!IsSupportedImage(name));
}

TEST(PageListFiltersAndSorts)
{
    const auto pages = BuildPageList({{"ccc.jpg"}, {"note.txt"}, {"sub.jpg", true}, {"a.PNG"}, {"bb.gif"}}, ByLength);
    CHECK(Names(pages) == (std::vector<std::string>{"a.PNG", "bb.gif", "ccc.jpg"}));
}

TEST(PageListOrderDoesNotDependOnInput)
{
    // 比較結果が同じ名前も、いつも同じ順にする
    const std::vector<std::string> expected{"A.jpg", "B.jpg", "a.jpg"};
    CHECK(Names(BuildPageList({{"a.jpg"}, {"B.jpg"}, {"A.jpg"}}, ByLength)) == expected);
    CHECK(Names(BuildPageList({{"B.jpg"}, {"A.jpg"}, {"a.jpg"}}, ByLength)) == expected);
}

TEST(PageListKeepsFileInfo)
{
    const auto pages = BuildPageList({{"bb.jpg", false, 20, true}, {"a.jpg", false, 10}}, ByLength);
    CHECK(pages.size() == 2 && pages[0].bytes == 10 && !pages[0].notDownloaded && pages[1].bytes == 20 && pages[1].notDownloaded);
}

TEST(PageListSizes)
{
    CHECK(BuildPageList({}, ByLength).empty());
    CHECK(BuildPageList({{"a.txt"}}, ByLength).empty());
    CHECK_EQ(BuildPageList({{"a.jpg"}}, ByLength).size(), 1u);

    std::vector<FileEntry> many;
    for (int i = 100000; i > 0; --i) many.push_back({std::to_string(i) + ".jpg"});
    const auto pages = BuildPageList(std::move(many), ByLength);
    CHECK_EQ(pages.size(), 100000u);
    if (pages.size() == 100000u) {
        CHECK_EQ(pages.front().name, "1.jpg");
        CHECK_EQ(pages.back().name, "100000.jpg");
    }
}
