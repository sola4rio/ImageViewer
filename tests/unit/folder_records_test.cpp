#include "core/folder_records.h"
#include "core/rating.h"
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
    const std::vector<FolderRecord> records{{"C:\\写真\\旅行", 1798675200, "10.jpg"}, {"\\\\nas\\a\tb\nc", 0, ""}, {"D:\\\\t", UINT64_MAX, "x\ty\\n"},
                                            {"E:\\small", 5, "1.png", true}, {"F:\\", 0, "", true}, {"G:\\", 0, "", false, 1}, {"H:\\", 7, "a", true, 5},
                                            {"I:\\", 0, "", false, 0, {{"10,5.jpg", 5, 6}, {"2\t\\.jpg", 0, UINT64_MAX}, {"写真.png", UINT64_MAX, 0}}}};
    const ParsedRecords parsed = ParseRecords(FormatRecords(records));
    CHECK(parsed.status == StateStatus::Ok);
    CHECK(parsed.records == records);
    const ParsedRecords empty = ParseRecords(FormatRecords({}));
    CHECK(empty.status == StateStatus::Ok && empty.records.empty());
}

TEST(ReadableRecordsSurviveDamage)
{
    const std::vector<FolderRecord> records{{"C:\\a", 1, "1.jpg"}, {"C:\\b", 2, "2.jpg", true}, {"C:\\c", 3, "3.jpg"}};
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
    text.replace(text.find(" 4\n"), 3, " 5\n");
    const ParsedRecords parsed = ParseRecords(text);
    CHECK(parsed.status == StateStatus::Newer && parsed.records.empty());
}

TEST(RecordsOfFirstVersionAreRead)
{
    const ParsedRecords parsed = ParseRecords("ImageViewer-records 1\nfolder\tC:\\\\a\t100\t1.jpg\nend\t1\n");
    CHECK(parsed.status == StateStatus::Ok);
    CHECK(parsed.records == (std::vector<FolderRecord>{{"C:\\a", 100, "1.jpg"}}));
    const ParsedRecords unknown = ParseRecords("ImageViewer-records 2\nfolder\tC:\\\\a\t100\t1.jpg\tother\nend\t1\n");
    CHECK(unknown.status == StateStatus::Damaged && unknown.records.empty());
}

TEST(RecordsOfSecondVersionAreRead)
{
    const ParsedRecords parsed = ParseRecords("ImageViewer-records 2\nfolder\tC:\\\\a\t100\t1.jpg\tstretch\nend\t1\n");
    CHECK(parsed.status == StateStatus::Ok);
    CHECK(parsed.records == (std::vector<FolderRecord>{{"C:\\a", 100, "1.jpg", true}}));
    for (const std::string_view bad : {"0", "6", "-1", "", "x", "5 "}) { // 範囲外の評価は使わない
        const ParsedRecords damaged = ParseRecords("ImageViewer-records 3\nfolder\tC:\\\\a\t100\t1.jpg\trating=" + std::string(bad) + "\nend\t1\n");
        CHECK(damaged.status == StateStatus::Damaged && damaged.records.empty());
    }
}

TEST(RecordsOfThirdVersionAreRead)
{
    const ParsedRecords parsed = ParseRecords("ImageViewer-records 3\nfolder\tC:\\\\a\t100\t1.jpg\tstretch\trating=5\nend\t1\n");
    CHECK(parsed.status == StateStatus::Ok);
    CHECK(parsed.records == (std::vector<FolderRecord>{{"C:\\a", 100, "1.jpg", true, 5}}));
    // 読み違えた印で、ほかのファイルを消さない
    for (const std::string_view bad : {"mark=", "mark=1", "mark=1,2", "mark=1,2,", "mark=,2,a", "mark=1,,a", "mark=-1,2,a", "mark=1,2,\\q", "mark=1,2,b\tmark=1,2,a", "mark=1,2,a\tmark=1,2,a"}) {
        const ParsedRecords damaged = ParseRecords("ImageViewer-records 4\nfolder\tC:\\\\a\t100\t1.jpg\t" + std::string(bad) + "\nend\t1\n");
        CHECK(damaged.status == StateStatus::Damaged && damaged.records.empty());
    }
}

TEST(MarksAreToggledAndOutliveHistory)
{
    constexpr uint64_t kDay = 86400, kNow = 1000 * kDay;
    FolderRecords records(Lower);
    CHECK(records.Marks("c:\\a").empty() && !records.Marked("c:\\a", "1.jpg"));
    CHECK(records.ToggleMark("C:\\A", {"2.jpg", 20, 200}));
    CHECK(records.ToggleMark("c:\\a", {"1.jpg", 10, 100}));
    CHECK(records.ToggleMark("C:\\A", {"3.jpg", 30, 300}));
    CHECK(records.Marked("c:\\a", "1.jpg") && !records.Marked("c:\\a", "1.JPG") && !records.Marked("c:\\b", "1.jpg"));
    CHECK(!records.ToggleMark("C:\\A", {"2.jpg", 21, 201})); // 変わっていても外せる
    CHECK(records.Marks("c:\\a") == (std::vector<FileMark>{{"1.jpg", 10, 100}, {"3.jpg", 30, 300}}));

    records.SetViewed("C:\\A", kNow - 9 * kDay, "1.jpg");
    CHECK_EQ(records.RemoveExpired(kNow, 1, [](const std::string&) { return false; }), 1u);
    records.Remove("c:\\a");
    records.Clear();
    CHECK(records.Marks("c:\\a").size() == 2 && records.ViewedAt("c:\\a") == 0);

    CHECK_EQ(records.KeepMarks("c:\\a", {{"0.jpg"}, {"3.jpg"}, {"1.jpg"}}), 0u);
    CHECK_EQ(records.KeepMarks("c:\\a", {{"3.jpg"}, {"2.jpg"}}), 1u); // なくなったファイルの印だけを外す
    CHECK_EQ(records.KeepMarks("c:\\none", {}), 0u);
    records.RemoveMarks("c:\\a", {"x", "3.jpg"});
    records.RemoveMarks("c:\\none", {"3.jpg"});
    CHECK(records.Marks("c:\\a").empty() && !records.Find("c:\\none"));
    records.Clear();
    CHECK_EQ(records.Count(), 0u);
}

TEST(ClearingMarksKeepsTheRestOfTheRecord)
{
    FolderRecords records(Lower);
    for (const char* name : {"1.jpg", "2.jpg"}) records.ToggleMark("C:\\A", {name, 10, 100});
    records.ToggleMark("C:\\B", {"1.jpg", 10, 100});
    records.SetRating("C:\\A", 4);
    records.SetViewed("C:\\A", 500, "2.jpg");
    CHECK_EQ(records.ClearMarks("c:\\a"), 2u);
    CHECK(records.Marks("c:\\a").empty() && records.Marks("c:\\b").size() == 1);
    CHECK(records.Rating("c:\\a") == 4 && records.ViewedAt("c:\\a") == 500);
    CHECK_EQ(records.ClearMarks("c:\\a"), 0u);
    CHECK(records.ClearMarks("c:\\none") == 0 && !records.Find("c:\\none"));
}

TEST(MergeKeepsMarksOfBoth)
{
    FolderRecords records(Lower);
    records.SetViewed("a", 200, "new");
    records.ToggleMark("a", {"2", 2, 2});
    records.Merge({{"A", 100, "old", false, 0, {{"1", 1, 1}, {"2", 9, 9}, {"3", 3, 3}}}, {"b", 100, "old", false, 0, {{"1", 1, 1}}}});
    CHECK(records.Marks("a") == (std::vector<FileMark>{{"1", 1, 1}, {"2", 2, 2}, {"3", 3, 3}}));
    CHECK(records.Find("a")->lastViewed == "new" && records.Marked("b", "1"));
}

TEST(RatingsOutliveHistory)
{
    constexpr uint64_t kDay = 86400, kNow = 1000 * kDay;
    FolderRecords records(Lower);
    records.SetRating("C:\\B", 3);
    records.SetViewed("C:\\A", kNow - 9 * kDay, "1.jpg");
    records.SetRating("c:\\a", 5);
    records.SetViewed("C:\\C", kNow - 9 * kDay, "1.jpg");
    CHECK(records.Rating("c:\\a") == 5 && records.Rating("c:\\b") == 3 && records.Rating("c:\\c") == 0 && records.Rating("c:\\d") == 0);
    const std::vector<FolderRecord> rated = records.Rated();
    CHECK(rated.size() == 2 && rated[0].path == "C:\\A" && rated[0].lastViewed == "1.jpg" && rated[1].path == "C:\\B");
    CHECK_EQ(records.RemoveExpired(kNow, 1, [](const std::string&) { return false; }), 2u);
    CHECK(records.Rating("c:\\a") == 5 && records.ViewedAt("c:\\a") == 0 && records.Count() == 2);
    records.Remove("c:\\a");
    records.Clear();
    CHECK(records.Rating("c:\\a") == 5 && records.Rating("c:\\b") == 3);
    records.SetRating("C:\\A", 0);
    CHECK_EQ(records.Rated().size(), 1u);
    records.SetViewed("C:\\B", kNow, "9.jpg");
    records.ResetPosition("c:\\b"); // 位置だけを消す
    records.ResetPosition("c:\\none");
    CHECK(records.Find("c:\\b")->lastViewed.empty() && records.ViewedAt("c:\\b") == kNow && records.Rating("c:\\b") == 3 && !records.Find("c:\\none"));

    FolderRecords current(Lower);
    current.SetViewed("a", 200, "new");
    current.Merge({{"A", 100, "old", false, 4}, {"b", 100, "old", false, 2}});
    CHECK(current.Rating("a") == 4 && current.Find("a")->lastViewed == "new" && current.Rating("b") == 2);
}

TEST(ChoicesOutliveHistory)
{
    constexpr uint64_t kDay = 86400, kNow = 1000 * kDay;
    FolderRecords records(Lower);
    records.SetStretch("C:\\A", true); // 見たと数える前でも決められる
    CHECK(records.Stretch("c:\\a") && !records.Stretch("c:\\b") && records.History(kNow, 30).empty());
    records.SetViewed("C:\\A", kNow - 9 * kDay, "1.jpg");
    records.SetViewed("C:\\B", kNow - 9 * kDay, "2.jpg");
    CHECK(records.Stretch("c:\\a"));
    const auto none = [](const std::string&) { return false; };
    CHECK_EQ(records.RemoveExpired(kNow, 1, none), 2u);
    CHECK_EQ(records.RemoveExpired(kNow, 1, none), 0u); // 残したものを、何度も数えない
    CHECK(records.Count() == 1 && records.Stretch("c:\\a") && records.ViewedAt("c:\\a") == 0 && records.Find("c:\\a")->lastViewed.empty());
    records.SetViewed("C:\\A", kNow, "1.jpg");
    records.Remove("c:\\a");
    CHECK(records.Stretch("c:\\a") && records.ViewedAt("c:\\a") == 0);
    records.SetViewed("C:\\A", kNow, "1.jpg");
    records.SetViewed("C:\\B", kNow, "2.jpg");
    records.Clear();
    CHECK(records.Count() == 1 && records.Stretch("c:\\a") && records.ViewedAt("c:\\a") == 0);
    records.SetStretch("C:\\A", false);
    CHECK_EQ(records.RemoveExpired(kNow, 1, none), 1u); // 決めたことがなくなれば、残さない

    FolderRecords current(Lower); // 前回の記録を読み終える前に見ていても、決めたことは失わない
    current.SetViewed("a", 200, "new");
    current.Merge({{"A", 100, "old", true}});
    CHECK(current.Stretch("a") && current.Find("a")->lastViewed == "new");
}

TEST(HistoryIsNewestFirstWithinDays)
{
    constexpr uint64_t kDay = 86400, kNow = 1000 * kDay;
    FolderRecords records(Lower);
    CHECK(records.History(kNow, 30).empty());
    records.SetViewed("b", kNow - 5, "b.jpg");
    records.SetViewed("A", kNow - 5, "a.jpg");
    records.SetViewed("limit", kNow - 30 * kDay, "");
    records.SetViewed("expired", kNow - 30 * kDay - 1, "");
    records.SetViewed("future", kNow + kDay, ""); // PC の時計を戻した
    records.SetViewed("never", 0, "");
    std::string paths;
    for (const FolderRecord& record : records.History(kNow, 30)) paths += record.path + " ";
    CHECK_EQ(paths, "future A b limit ");
    CHECK_EQ(records.History(kNow, 365).size(), 5u);
    CHECK_EQ(records.History(0, 30).size(), 5u);
}

TEST(ExpiredRecordsAreRemovedExceptListed)
{
    constexpr uint64_t kDay = 86400, kNow = 1000 * kDay;
    FolderRecords records(Lower);
    records.SetViewed("New", kNow, "");
    records.SetViewed("Limit", kNow - kDay, "");
    records.SetViewed("Listed", kNow - 2 * kDay, "7.jpg");
    records.SetViewed("Old", kNow - 2 * kDay, "");
    records.SetViewed("Future", kNow + 1, "");
    const auto listed = [](const std::string& key) { return key == "listed"; };
    CHECK_EQ(records.RemoveExpired(kNow, 1, listed), 1u);
    CHECK(!records.Find("old") && records.Find("new") && records.Find("limit") && records.Find("future"));
    CHECK_EQ(records.Find("listed")->lastViewed, "7.jpg");
    CHECK_EQ(records.History(kNow, 1).size(), 3u); // 登録中でも、期限を過ぎたものは履歴に出さない
    CHECK_EQ(records.RemoveExpired(kNow, 1, listed), 0u);
    records.Remove("new");
    records.Remove("none");
    CHECK(!records.Find("new") && records.Count() == 3);
    records.Clear();
    CHECK_EQ(records.Count(), 0u);
}

TEST(ManyRecordsAreSortedAndExpired)
{
    FolderRecords records(Lower);
    for (uint64_t i = 0; i < 10000; ++i) records.SetViewed("folder" + std::to_string(i), 1 + i * 7919 % 10000, "");
    const std::vector<FolderRecord> history = records.History(10000, 1);
    CHECK_EQ(history.size(), 10000u);
    CHECK(std::ranges::is_sorted(history, std::ranges::greater(), &FolderRecord::viewedAt));
    CHECK_EQ(records.RemoveExpired(86400 + 5000, 1, [](const std::string&) { return false; }), 4999u);
}

TEST(RatingStepsThroughNone)
{
    for (int rating = 0; rating < iv::kMaxRating; ++rating) {
        CHECK_EQ(iv::StepRating(rating, 1), rating + 1);
        CHECK_EQ(iv::StepRating(rating + 1, -1), rating);
    }
    CHECK_EQ(iv::StepRating(iv::kMaxRating, 1), 0);
    CHECK_EQ(iv::StepRating(0, -1), iv::kMaxRating);
}