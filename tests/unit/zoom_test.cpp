#include "core/zoom.h"
#include "test.h"

#include <cmath>

using namespace iv;

namespace {
constexpr Size kSource{6000, 4000}, kArea{1920, 1080};
constexpr Point kCenter{960, 540};
} // namespace

TEST(ZoomLevels)
{
    Zoom z;
    CHECK_EQ(z.Percent(), 100);
    CHECK(!z.CanZoomOut() && !z.Step(-1, kCenter, kSource, kArea));
    for (const int percent : {150, 200, 300, 400}) {
        CHECK(z.CanZoomIn() && z.Step(1, kCenter, kSource, kArea));
        CHECK_EQ(z.Percent(), percent);
    }
    CHECK(!z.CanZoomIn() && !z.Step(1, kCenter, kSource, kArea));
    CHECK(z.Step(-10, kCenter, kSource, kArea));
    CHECK_EQ(z.Percent(), 100);
}

TEST(ZoomPlacesImage)
{
    Zoom z;
    CHECK(z.Place(kSource, kArea) == (Rect{150, 0, 1770, 1080}));
    CHECK(z.Step(2, kCenter, kSource, kArea));
    CHECK(z.Place(kSource, kArea) == (Rect{-660, -540, 2580, 1620}));
    z.Reset();
    CHECK(z.Place(kSource, kArea) == (Rect{150, 0, 1770, 1080}));
}

TEST(ZoomKeepsPointUnderCursor)
{
    Zoom z;
    CHECK(z.Step(2, kCenter, kSource, kArea));
    const Point at{1200, 400};
    const auto position = [&] {
        const Rect r = z.Place(kSource, kArea);
        return Point{(at.x - r.left) / (r.right - r.left), (at.y - r.top) / (r.bottom - r.top)};
    };
    const Point before = position();
    CHECK(z.Step(1, at, kSource, kArea));
    const Point after = position();
    CHECK(std::abs(before.x - after.x) < 0.001 && std::abs(before.y - after.y) < 0.001);
}

TEST(MovingStopsAtImageEdge)
{
    Zoom z;
    z.Move(500, 500, kSource, kArea); // 100% では動かない
    CHECK(z.Place(kSource, kArea) == (Rect{150, 0, 1770, 1080}));
    CHECK(z.Step(2, kCenter, kSource, kArea));
    z.Move(100, -50, kSource, kArea);
    CHECK(z.Place(kSource, kArea) == (Rect{-560, -590, 2680, 1570}));
    z.Move(1e9, 1e9, kSource, kArea);
    CHECK(z.Place(kSource, kArea) == (Rect{0, 0, 3240, 2160}));
    z.Move(-10, 0, kSource, kArea); // 行き過ぎた分は溜めない
    CHECK_EQ(z.Place(kSource, kArea).left, -10);
}

TEST(ZoomDecodeSizeFollowsLevel)
{
    Zoom z;
    CHECK(z.DecodeSize(kSource, kArea) == (Size{1620, 1080}));
    CHECK(z.Step(2, kCenter, kSource, kArea));
    CHECK(z.DecodeSize(kSource, kArea) == (Size{3240, 2160}));
    CHECK(z.Step(2, kCenter, kSource, kArea));
    CHECK(z.DecodeSize(kSource, kArea) == kSource); // 元の大きさを超えない
    CHECK(z.DecodeSize({100, 50}, kArea) == (Size{100, 50}));
}

TEST(ZoomDecodeSizeIsCapped)
{
    Zoom z;
    CHECK(z.Step(4, kCenter, {30000, 20000}, {3840, 2160}));
    const Size big = z.DecodeSize({30000, 20000}, {3840, 2160});
    CHECK(uint64_t{big.width} * big.height * 4 <= 256u << 20);
    CHECK(uint64_t{big.width} * big.height * 4 > 250u << 20);
    CHECK(std::abs(double(big.width) / big.height - 1.5) < 0.01);
    const Size wide = z.DecodeSize({100000, 100}, {8000, 1000});
    CHECK(wide.width <= 16384 && wide.height >= 1);
}

TEST(SmallImagesCanBeEnlarged)
{
    Zoom z;
    CHECK(z.Step(2, kCenter, {100, 50}, kArea));
    CHECK(z.Place({100, 50}, kArea) == (Rect{860, 490, 1060, 590}));
}

// 展開する側がもう一度 Fit を通しても変わらないこと。変わると、鮮明な画像が届いても足りないと判定し続ける。
TEST(ZoomDecodeSizeSurvivesFit)
{
    for (const Size source : {Size{1654, 2339}, Size{4000, 3000}, Size{6000, 4000}, Size{30001, 19999}, Size{100000, 100}, Size{37, 9001}})
        for (const Size area : {Size{1920, 1080}, Size{1920, 1040}, Size{3840, 2160}, Size{1001, 777}}) {
            Zoom z;
            do {
                const Size size = z.DecodeSize(source, area);
                CHECK(Fit(source, size) == size);
            } while (z.Step(1, {0, 0}, source, area));
        }
}

TEST(ZoomStretchesSmallImages)
{
    constexpr Size kSmall{400, 200}, kSquare{1000, 1000};
    Zoom zoom;
    CHECK(zoom.Place(kSmall, kSquare) == (Rect{300, 400, 700, 600}));
    zoom.SetStretch(true);
    CHECK(zoom.Place(kSmall, kSquare) == (Rect{0, 250, 1000, 750}));
    CHECK_EQ(zoom.Percent(), 100); // 引き伸ばした後の大きさが 100%
    CHECK(zoom.DecodeSize(kSmall, kSquare) == kSmall); // 展開する大きさは、元の大きさを超えない
    CHECK(zoom.Step(2, {500, 500}, kSmall, kSquare));
    CHECK(zoom.Place(kSmall, kSquare) == (Rect{-500, 0, 1500, 1000}));
    zoom.Reset();
    CHECK(zoom.Stretch() && zoom.Place(kSmall, kSquare) == (Rect{0, 250, 1000, 750}));
    CHECK(zoom.Place({4000, 1000}, kSquare) == (Rect{0, 375, 1000, 625})); // 大きい画像は変わらない
}
