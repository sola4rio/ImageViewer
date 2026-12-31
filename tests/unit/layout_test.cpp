#include "core/layout.h"
#include "test.h"

using namespace iv;

TEST(FitKeepsAspectRatio)
{
    CHECK(Fit({4000, 3000}, {1920, 1080}) == (Size{1440, 1080}));
    CHECK(Fit({3000, 4000}, {1920, 1080}) == (Size{810, 1080}));
    CHECK(Fit({3840, 1080}, {1920, 1080}) == (Size{1920, 540}));
    CHECK(Fit({1920, 1080}, {1920, 1080}) == (Size{1920, 1080}));
}

TEST(FitDoesNotEnlarge) { CHECK(Fit({100, 50}, {1920, 1080}) == (Size{100, 50})); }

TEST(FillEnlargesSmallImages)
{
    CHECK(Fill({100, 50}, {1920, 1080}) == (Size{1920, 960}));
    CHECK(Fill({50, 100}, {1920, 1080}) == (Size{540, 1080}));
    CHECK(Fill({3840, 1080}, {1920, 1080}) == Fit({3840, 1080}, {1920, 1080})); // 大きい画像は変わらない
    CHECK(Fill({1, 1}, {3840, 2160}) == (Size{2160, 2160}));
    CHECK(Fill({10000, 1}, {1920, 1080}) == (Size{1920, 1}));
    CHECK(Fill({0, 5}, {1920, 1080}) == (Size{1, 1}));
}

TEST(FitExtremeSizes)
{
    CHECK(Fit({100000, 1}, {1000, 1000}) == (Size{1000, 1}));
    CHECK(Fit({1, 100000}, {1000, 1000}) == (Size{1, 1000}));
    CHECK(Fit({4000, 3000}, {0, 0}) == (Size{1, 1}));
    CHECK(Fit({0, 0}, {100, 100}) == (Size{1, 1}));
    CHECK(Fit({UINT32_MAX, UINT32_MAX}, {100, 100}) == (Size{100, 100}));
}

TEST(CenterPlacesImage)
{
    CHECK(Center({100, 50}, {200, 100}) == (Rect{50, 25, 150, 75}));
    CHECK(Center({200, 100}, {200, 100}) == (Rect{0, 0, 200, 100}));
    CHECK(Center({101, 1}, {200, 2}) == (Rect{49, 0, 150, 1}));
}

TEST(DpiScaling)
{
    CHECK_EQ(ScaleForDpi(40, 96), 40);
    CHECK_EQ(ScaleForDpi(40, 144), 60);
    CHECK_EQ(ScaleForDpi(41, 144), 62);
    CHECK_EQ(ScaleForDpi(40, 192), 80);
}

TEST(OrientationSwapsSides)
{
    for (int o = 1; o <= 8; ++o) CHECK_EQ(SwapsSides(o), o >= 5);
    CHECK(!SwapsSides(0) && !SwapsSides(9));
    CHECK(OrientedSize({4000, 3000}, 6) == (Size{3000, 4000}));
    CHECK(OrientedSize({4000, 3000}, 3) == (Size{4000, 3000}));
}

TEST(PositionLengthShowsProgress)
{
    CHECK(PositionLength(0, 0, 1000, 4) == 0 && PositionLength(0, 1, 1000, 4) == 0); // 1ページだけなら出さない
    CHECK(PositionLength(0, 2, 1000, 4) == 500 && PositionLength(1, 2, 1000, 4) == 1000);
    CHECK(PositionLength(0, 4, 1000, 4) == 250 && PositionLength(2, 4, 1000, 4) == 750);
    CHECK(PositionLength(0, 100000, 1000, 4) == 4 && PositionLength(99999, 100000, 1000, 4) == 1000); // 多くても、先頭が見える
    CHECK(PositionLength(9, 4, 1000, 4) == 1000);
    CHECK(PositionLength(0, 2, 0, 4) == 0 && PositionLength(0, 9, 3, 4) == 3); // 狭い画面をはみ出さない
}
