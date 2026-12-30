#include "core/folder_records.h"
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

} // namespace

TEST(RecordsIgnoreCaseOfPath)
{
    FolderRecords records(Lower);
    CHECK(!records.Find("c:\\a") && records.ViewedAt("c:\\a") == 0);
    records.SetViewed("C:\\A", 100, "1.jpg");
    records.SetViewed("c:\\a", 200, "2.jpg");
    CHECK_EQ(records.Count(), 1u);
    CHECK_EQ(records.ViewedAt("c:\\a"), 200u);
    CHECK_EQ(records.Find("c:\\a")->lastViewed, "2.jpg");
}

TEST(MergeKeepsNewerRecord)
{
    FolderRecords records(Lower);
    records.SetViewed("a", 200, "new"); // 前回の記録を読み終える前に見た
    records.SetViewed("b", 100, "old");
    records.Merge({{"A", 150, "saved"}, {"b", 300, "saved"}, {"c", 50, "saved"}, {"C", 40, "duplicate"}});
    CHECK_EQ(records.Count(), 3u);
    CHECK_EQ(records.Find("a")->lastViewed, "new");
    CHECK_EQ(records.Find("b")->lastViewed, "saved");
    CHECK_EQ(records.ViewedAt("c"), 50u);
}

TEST(RecordsRoundTrip)
{
    const std::vector<FolderRecord> records{{"C:\\写真\\旅行", 1798675200, "10.jpg"}, {"\\\\nas\\a\tb\nc", 0, ""}, {"D:\\\\t", UINT64_MAX, "x\ty\\n"}};
    const ParsedRecords parsed = ParseRecords(FormatRecords(records));
    CHECK(parsed.status == StateStatus::Ok);
    CHECK(parsed.records == records);
    const ParsedRecords empty = ParseRecords(FormatRecords({}));
    CHECK(empty.status == StateStatus::Ok && empty.records.empty());
}

TEST(ReadableRecordsSurviveDamage)
{
    const std::vector<FolderRecord> records{{"C:\\a", 1, "1.jpg"}, {"C:\\b", 2, "2.jpg"}, {"C:\\c", 3, "3.jpg"}};
    const std::string text = FormatRecords(records);
    for (size_t length = 0; length < text.size(); ++length) { // どこで途切れても気付き、読めた分は正しい
        const ParsedRecords parsed = ParseRecords(std::string_view(text).substr(0, length));
        CHECK(parsed.status == StateStatus::Damaged);
        CHECK(parsed.records.size() <= records.size() && std::equal(parsed.records.begin(), parsed.records.end(), records.begin()));
    }
    for (const std::string_view bad : {"\tx\t", "\t-1\t", "\\q\t2\t", "\t"}) {
        std::string damaged = text;
        damaged.replace(damaged.find("\t2\t"), 3, bad);
        const ParsedRecords parsed = ParseRecords(damaged);
        CHECK(parsed.status == StateStatus::Damaged);
        CHECK(parsed.records == (std::vector<FolderRecord>{records[0], records[2]})); // 壊れた行だけを除く
    }
    CHECK(ParseRecords(text + "extra\n").status == StateStatus::Damaged);
    CHECK(ParseRecords(text + "extra").status == StateStatus::Damaged);
    const ParsedRecords zeros = ParseRecords(std::string(1000, '\0'));
    CHECK(zeros.status == StateStatus::Damaged && zeros.records.empty());
}

TEST(NewerRecordsAreNotMisread)
{
    std::string text = FormatRecords({{"C:\\a", 1, ""}});
    text.replace(text.find(" 1\n"), 3, " 2\n");
    const ParsedRecords parsed = ParseRecords(text);
    CHECK(parsed.status == StateStatus::Newer && parsed.records.empty());
}
