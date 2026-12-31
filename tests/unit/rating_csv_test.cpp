#include "core/rating_csv.h"
#include "test.h"

using namespace iv;

TEST(RatingCsvIsQuoted)
{
    const auto record = [](std::string path, int rating) { return FolderRecord{std::move(path), 100, "1.jpg", true, rating}; };
    CHECK_EQ(FormatRatingCsv({}), "\xEF\xBB\xBFパス,評価\r\n");
    CHECK_EQ(FormatRatingCsv({record("C:\\写真\\旅行 2026", 5), record("\\\\nas\\a,b", 1), record("D:\\\"引用\"", 3), record("E:\\x\ny", 2), record("E:\\'=1", 4)}),
             "\xEF\xBB\xBFパス,評価\r\n"
             "C:\\写真\\旅行 2026,5\r\n"
             "\"\\\\nas\\a,b\",1\r\n"
             "\"D:\\\"\"引用\"\"\",3\r\n"
             "\"E:\\x\ny\",2\r\n"
             "E:\\'=1,4\r\n");
}
