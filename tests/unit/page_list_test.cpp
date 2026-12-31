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

namespace {
FileEntry Pdf(std::string name, uint32_t pages, LoadError error = LoadError::None)
{
    FileEntry file{std::move(name), false, 100};
    file.pdfPages = pages;
    file.error = error;
    return file;
}
std::vector<std::string> Positions(const std::vector<PageInfo>& pages)
{
    std::vector<std::string> positions;
    for (const PageInfo& page : pages) positions.push_back(PagePosition(page));
    return positions;
}
} // namespace

TEST(PdfPagesAreListedAtFilePosition)
{
    const auto pages = BuildPageList({{"ddddd.jpg"}, Pdf("bb.PDF", 3), {"a.jpg"}, Pdf("ccc.pdf", 1)}, ByLength);
    CHECK(Positions(pages) == (std::vector<std::string>{"a.jpg", "bb.PDF|1", "bb.PDF|2", "bb.PDF|3", "ccc.pdf|1", "ddddd.jpg"}));
    CHECK(pages[0].pdfPage == 0 && pages[0].pdfPages == 0 && pages[2].pdfPages == 3 && pages[2].bytes == 100);
    CHECK(FirstOfFile(pages[3], 3) == 1 && FirstOfFile(pages[5], 5) == 5);
}

TEST(UnreadablePdfIsOnePage)
{
    const auto pages = BuildPageList({Pdf("a.pdf", 0, LoadError::PasswordNeeded), {"bb.jpg"}}, ByLength);
    CHECK(pages.size() == 2 && pages[0].error == LoadError::PasswordNeeded && pages[0].pdfPage == 1 && pages[1].error == LoadError::None);
}

TEST(PositionIsFoundInPdf)
{
    const auto pages = BuildPageList({{"a.jpg"}, Pdf("bb.pdf", 3), {"ccc.jpg"}}, ByLength);
    CHECK_EQ(FindPosition(pages, "bb.pdf|1", ByLength), 1u);
    CHECK_EQ(FindPosition(pages, "bb.pdf|3", ByLength), 3u);
    CHECK_EQ(FindPosition(pages, "bb.pdf|4", ByLength), 4u); // ページが減った。次のファイルへ
    CHECK_EQ(FindPosition(pages, "bb.pdf", ByLength), 1u);
    CHECK_EQ(FindPosition(pages, "ccc.jpg", ByLength), 4u);
    CHECK_EQ(FindPosition(pages, "", ByLength), 0u);
    for (const char* odd : {"bb.pdf|", "bb.pdf|x", "bb.pdf|0", "bb.pdf|99999999999999"}) CHECK_EQ(FindPosition(pages, odd, ByLength), 1u);

    const auto last = BuildPageList({{"a.jpg"}, Pdf("bb.pdf", 2)}, ByLength);
    CHECK_EQ(FindPosition(last, "bb.pdf|5", ByLength), 0u);
    CHECK_EQ(FindPosition(last, "ccc.pdf|5", ByLength), 0u);
    // 一時的に開けないときは、その PDF に留まる
    const auto broken = BuildPageList({Pdf("bb.pdf", 0, LoadError::InUse), {"ccc.jpg"}}, ByLength);
    CHECK_EQ(FindPosition(broken, "bb.pdf|3", ByLength), 0u);
}
