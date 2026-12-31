#include "core/settings.h"
#include "test.h"

using namespace iv;

namespace {
constexpr uint64_t kGb = 1ull << 30;
}

TEST(SettingsAreRestored)
{
    CHECK(ParseSettings(FormatSettings({})).settings == Settings{} && ParseSettings(FormatSettings({})).status == StateStatus::Ok);
    const Settings changed{2048, false, "D:\\複製\t1\\n", 500, 1, true, {"C:\\前", "E:\\"}};
    const ParsedSettings parsed = ParseSettings(FormatSettings(changed));
    CHECK(parsed.status == StateStatus::Ok && parsed.settings == changed);
}

TEST(NextOpenFolderIsParent)
{
    CHECK_EQ(NextOpenFolder("C:\\写真\\旅行"), "C:\\写真");
    CHECK_EQ(NextOpenFolder("C:\\写真\\旅行\\"), "C:\\写真");
    CHECK_EQ(NextOpenFolder("\\\\nas\\共有\\旅行\\1"), "\\\\nas\\共有\\旅行");
    CHECK_EQ(NextOpenFolder("\\\\nas\\共有\\旅行"), "\\\\nas\\共有");
    CHECK_EQ(NextOpenFolder("C:\\写真"), "C:\\"); // C: だけでは、別の場所を指す
    CHECK_EQ(NextOpenFolder("D:\\"), "D:\\"); // 親がない
    CHECK_EQ(NextOpenFolder("\\\\nas\\共有"), "\\\\nas\\共有");
    CHECK_EQ(NextOpenFolder("\\\\nas\\共有\\"), "\\\\nas\\共有");
    CHECK_EQ(NextOpenFolder(""), "");
}

TEST(OpenFolderIsRestored)
{
    Settings settings;
    settings.openFolder = "\\\\nas\\写真\t1";
    CHECK(ParseSettings(FormatSettings(settings)).settings == settings);
    CHECK(ParseSettings("ImageViewer-settings 1\nend\n").settings.openFolder.empty()); // この項目がなかった版の設定
}

TEST(KeepRatingIsRestored)
{
    for (int rating = 0; rating <= 5; ++rating) {
        Settings settings;
        settings.keepRating = rating;
        CHECK(ParseSettings(FormatSettings(settings)).settings == settings);
    }
    CHECK_EQ(ParseSettings("ImageViewer-settings 1\nend\n").settings.keepRating, 4); // この項目がなかった版の設定
    CHECK_EQ(ParseSettings("ImageViewer-settings 1\nkeep-rating\t9\nend\n").settings.keepRating, 5);
}

TEST(DamagedSettingsAreDetected)
{
    const std::string text = FormatSettings({2048, false, "D:\\a", 100, 30, true, {"C:\\b"}});
    for (size_t length = 0; length < text.size(); ++length) CHECK(ParseSettings(text.substr(0, length)).status == StateStatus::Damaged);
    CHECK(ParseSettings(text + "x").status == StateStatus::Damaged);
    CHECK(ParseSettings("ImageViewer-settings 1\ncopy-gb\t-1\nend\n").status == StateStatus::Damaged);
    CHECK(ParseSettings("ImageViewer-settings 1\ncopy-folder\ta\\\nend\n").status == StateStatus::Damaged);
    CHECK(ParseSettings("ImageViewer-settings 2\n?").status == StateStatus::Newer);
}

TEST(SettingsFromOtherVersionsAreAccepted)
{
    // 項目が増える前と、増えた後のもの。範囲の外の値は収める
    const ParsedSettings parsed = ParseSettings("ImageViewer-settings 1\ncopy-gb\t9999\ncopy-days\t0\nfuture\tx\nend\n");
    CHECK(parsed.status == StateStatus::Ok && parsed.settings.copyGb == 500 && parsed.settings.copyDays == 1);
    CHECK(parsed.settings.copy && !parsed.settings.shrink && parsed.settings.memoryMb == 0);
}

TEST(AmountsOutsideRangeAreRejected)
{
    CHECK(MemoryMbRange(16 * kGb).min == 512 && MemoryMbRange(16 * kGb).max == 8192);
    CHECK_EQ(MemoryMbRange(kGb / 2).max, 512u);
    CHECK(ParseAmount("1", kCopyGbRange) == 1u && ParseAmount(" 500 ", kCopyGbRange) == 500u);
    for (const char* text : {"0", "501", "", " ", "-1", "+1", "1.5", "1 0", "１", "99999999999999999999999"}) CHECK(!ParseAmount(text, kCopyGbRange));
}

TEST(ShrinkSizeIsRestored)
{
    Settings settings;
    CHECK(ParseSettings(FormatSettings(settings)).settings.shrinkSize == Size{}); // まだ選んでいない
    settings.shrinkSize = {2560, 1440};
    CHECK(ParseSettings(FormatSettings(settings)).settings == settings); // オフでも、前に選んだ大きさを残す
    settings.shrink = true;
    CHECK(ParseSettings(FormatSettings(settings)).settings == settings);
    const ParsedSettings old = ParseSettings("ImageViewer-settings 1\nshrink\t1\nend\n");
    CHECK(old.settings.shrink && ShrinkArea(old.settings) == Size(1920, 1080)); // 大きさを選べなかった版の設定
    CHECK((ParseSettings("ImageViewer-settings 1\nshrink-size\t1\t99999\nend\n").settings.shrinkSize == Size{320, 16384}));
    for (const char* bad : {"", "1920", "1920\t", "1920\tx", "1920\t1080\t1"})
        CHECK(ParseSettings("ImageViewer-settings 1\nshrink-size\t" + std::string(bad) + "\nend\n").status == StateStatus::Damaged);
}

TEST(ShrinkChoicesStartWithMonitors)
{
    using Choices = std::vector<ShrinkChoice>;
    CHECK(ShrinkChoices({}) == (Choices{{{1920, 1080}, false}, {{2560, 1440}, false}, {{3840, 2160}, false}}));
    // 大きい順。同じ大きさは1つにまとめる
    CHECK(ShrinkChoices({{1920, 1080}, {3840, 2160}, {1920, 1080}, {1200, 1920}}) ==
          (Choices{{{3840, 2160}, true}, {{1200, 1920}, true}, {{1920, 1080}, true}, {{2560, 1440}, false}}));
}

TEST(SlidersCoverWholeRange)
{
    const SliderScale capacity{kCopyGbRange, 10}, days{kCopyDaysRange, 1}, memory{{512, 8086}, 256};
    CHECK(capacity.Last() == 50 && capacity.ValueAt(0) == 1 && capacity.ValueAt(1) == 10 && capacity.ValueAt(5) == 50 && capacity.ValueAt(50) == 500);
    CHECK(days.Last() == 364 && days.ValueAt(0) == 1 && days.ValueAt(13) == 14 && days.ValueAt(364) == 365);
    CHECK(memory.Last() == 30 && memory.ValueAt(1) == 768 && memory.ValueAt(29) == 7936 && memory.ValueAt(30) == 8086); // 端は、刻みに合わなくても選べる
    for (const SliderScale& scale : {capacity, days, memory}) {
        CHECK(scale.ValueAt(scale.Last() + 1) == scale.range.max);
        for (size_t i = 0; i <= scale.Last(); ++i) CHECK(scale.PositionOf(scale.ValueAt(i)) == i && (i == 0 || scale.ValueAt(i) > scale.ValueAt(i - 1)));
    }
}

TEST(SlidersShowNearestPosition)
{
    const SliderScale capacity{kCopyGbRange, 10}, memory{{512, 8086}, 256};
    CHECK(capacity.PositionOf(0) == 0 && capacity.PositionOf(4) == 0 && capacity.PositionOf(9) == 1 && capacity.PositionOf(54) == 5 && capacity.PositionOf(56) == 6);
    CHECK(capacity.PositionOf(498) == 50 && capacity.PositionOf(UINT64_MAX) == 50);
    CHECK(memory.PositionOf(8000) == 29 && memory.PositionOf(8080) == 30);
    const SliderScale fixed{{512, 512}, 256}; // メモリの少ない PC では、選ぶ余地がない
    CHECK(fixed.Last() == 0 && fixed.ValueAt(0) == 512 && fixed.PositionOf(600) == 0);
    const SliderScale narrow{{1, 5}, 10};
    CHECK(narrow.Last() == 1 && narrow.ValueAt(1) == 5 && narrow.PositionOf(4) == 1);
}

TEST(OverlappingFoldersAreDetected)
{
    CHECK(FoldersOverlap("c:\\a", "c:\\a") && FoldersOverlap("c:\\a", "c:\\a\\b") && FoldersOverlap("c:\\a\\b", "c:\\a") && FoldersOverlap("c:", "c:\\a"));
    CHECK(FoldersOverlap("c:\\", "c:\\a"));
    CHECK(!FoldersOverlap("c:\\a", "c:\\ab") && !FoldersOverlap("c:\\a", "d:\\a") && !FoldersOverlap("", "c:\\a"));
}

TEST(FolderOrderIsSaved)
{
    for (const FolderOrder order : {FolderOrder::Manual, FolderOrder::Newest, FolderOrder::Oldest}) {
        Settings settings;
        settings.order = order;
        const ParsedSettings parsed = ParseSettings(FormatSettings(settings));
        CHECK(parsed.status == StateStatus::Ok && parsed.settings.order == order);
    }
    std::string text = FormatSettings({});
    text.replace(text.find("manual"), 6, "rating"); // 新しい版で選んだ順
    const ParsedSettings unknown = ParseSettings(text);
    CHECK(unknown.status == StateStatus::Ok && unknown.settings.order == FolderOrder::Manual);
    text.erase(text.find("order\t"), 13); // 前の版で保存した設定
    CHECK(ParseSettings(text).status == StateStatus::Ok);
}

TEST(HistoryDaysAreKeptWithinRange)
{
    CHECK_EQ(ParseSettings("ImageViewer-settings 1\nend\n").settings.historyDays, 30u); // 前の版のファイル
    for (const auto& [text, days] : {std::pair{"0", 1u}, {"1", 1u}, {"45", 45u}, {"365", 365u}, {"366", 365u}}) {
        const ParsedSettings parsed = ParseSettings(std::string("ImageViewer-settings 1\nhistory-days\t") + text + "\nend\n");
        CHECK(parsed.status == StateStatus::Ok);
        CHECK_EQ(parsed.settings.historyDays, days);
    }
    Settings settings;
    settings.historyDays = 7;
    CHECK(ParseSettings(FormatSettings(settings)).settings == settings);
}
