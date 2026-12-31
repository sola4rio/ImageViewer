#include "core/log_text.h"
#include "core/settings.h"
#include "test.h"

using namespace iv;

namespace {
const LogTime kTime{2026, 12, 31, 9, 5, 7, 42};
}

TEST(LogLinesStayOnOneLine)
{
    CHECK_EQ(LogLine(kTime, 1234, "失敗 C:\\写真"), "2026-12-31 09:05:07.042 [1234] 失敗 C:\\写真\n");
    CHECK_EQ(LogLine(kTime, 1, "a\r\nb\tc\x7F"), "2026-12-31 09:05:07.042 [1] a??b?c?\n"); // 名前に改行があっても、別の行に見せない
    std::string longText(3999, 'x');
    longText += "あいう";
    const std::string line = LogLine(kTime, 1, longText);
    CHECK(line.ends_with("x...\n") && line.size() < 4100); // 文字の途中で切らない
    CHECK_EQ(OneLine("a\t1\nb\t2\n"), "a=1; b=2");
    CHECK_EQ(OneLine(""), "");
}

TEST(OnlyOwnLogsAreRemoved)
{
    const std::string name = LogFileName(kTime, 1);
    CHECK_EQ(name, "ImageViewer-20261231-090507-001.log");
    CHECK(IsLogFileName(name) && IsLogFileName(LogFileName(kTime, kLastLogPart)));
    for (const char* other : {"", "ImageViewer-20261231-090507-001.log.txt", "ImageViewer-2026123a-090507-001.log", "ImageViewer.log", "memo.log", "imageviewer-20261231-090507-001.log"}) CHECK(!IsLogFileName(other));

    LogTime later = kTime, earlier = kTime;
    later.second = 8;
    earlier.day = 1;
    const std::vector names{LogFileName(later, 1), std::string("memo.log"), LogFileName(kTime, 2), LogFileName(earlier, 1), name};
    CHECK((OldLogs(names, LogFileName(later, 1), 3) == std::vector{LogFileName(earlier, 1)}));
    CHECK((OldLogs(names, LogFileName(earlier, 1), 2) == std::vector{name, LogFileName(kTime, 2)})); // 時計が戻った後に作った、今のログは残す
    CHECK(OldLogs(names, LogFileName(later, 1), 4).empty() && OldLogs(names, LogFileName(later, 1), 100).empty());
    CHECK_EQ(OldLogs(names, LogFileName(later, 1), 1).size(), 3u);
    CHECK_EQ(OldLogs(names, LogFileName(later, 1), 0).size(), 3u);
}

TEST(LogNumbersAreNotReused)
{
    LogTime other = kTime;
    other.second = 8;
    CHECK_EQ(NextLogPart({}, kTime), 1);
    CHECK_EQ(NextLogPart({LogFileName(kTime, 3), LogFileName(kTime, 2), LogFileName(other, 9), "memo.log"}, kTime), 4); // 1 は消えた
    CHECK_EQ(NextLogPart({LogFileName(kTime, kLastLogPart)}, kTime), kLastLogPart + 1);
}

TEST(LogLimitsAreSaved)
{
    Settings settings;
    settings.logMb = 3;
    settings.logFiles = 20;
    CHECK(ParseSettings(FormatSettings(settings)).settings == settings);
    const ParsedSettings parsed = ParseSettings("ImageViewer-settings 1\nlog-mb\t0\nlog-files\t101\nend\n");
    CHECK(parsed.status == StateStatus::Ok && parsed.settings.logMb == 1 && parsed.settings.logFiles == 100);
    CHECK(ParseSettings("ImageViewer-settings 1\nend\n").settings.logMb == 10);
}
