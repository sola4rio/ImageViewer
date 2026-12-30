#include "core/tile_layout.h"
#include "test.h"

using namespace iv;

TEST(FourByFourTilesFit)
{
    for (const unsigned dpi : {96u, 144u, 192u})
        for (const Size area : {Size{1920, 1036}, Size{3840, 2072}, Size{1024, 700}}) {
            const uint32_t scrollBar = 17 * dpi / 96;
            const TileLayout t = LayOutTiles(area, scrollBar, dpi);
            CHECK_EQ(t.columns, 4u);
            CHECK(t.cell.width * 4 + scrollBar <= area.width);
            CHECK(t.cell.height * 4 <= area.height && t.cell.height * 5 > area.height);
            CHECK(t.picture.width < t.cell.width && t.picture.height < t.cell.height);
        }
    const TileLayout small = LayOutTiles({300, 100}, 17, 96); // 小さくても、つぶさない
    CHECK(small.picture.width >= 1 && small.picture.height >= 1 && small.columns >= 1);
}

TEST(InsertionFollowsNearestGap)
{
    const TileLayout t = LayOutTiles({817, 800}, 17, 96); // 1マス 200x200
    CHECK_EQ(t.cell.width, 200u);
    const auto at = [&](int x, int y) { return InsertionIndex(t, x, y, 6); };
    CHECK_EQ(at(0, 10), 0u);
    CHECK_EQ(at(99, 10), 0u);
    CHECK_EQ(at(101, 10), 1u);
    CHECK_EQ(at(701, 10), 4u);  // 行の右端は、次の行の先頭と同じ位置
    CHECK_EQ(at(5000, 10), 4u);
    CHECK_EQ(at(50, 210), 4u);
    CHECK_EQ(at(750, 210), 6u); // タイルのない所は末尾
    CHECK_EQ(at(50, 5000), 6u);
    CHECK_EQ(at(-50, -50), 0u);
    CHECK_EQ(InsertionIndex(t, 50, 50, 0), 0u);
}
