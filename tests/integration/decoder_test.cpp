#include "platform/image_decoder.h"
#include "platform/win_error.h"
#include "sample_image.h"
#include "temp_folder.h"
#include "test.h"

#include <random>
#include <string>

using namespace iv;
using namespace iv::test;

namespace {

// 四隅に近い点の色を、左上、右上、左下、右下の順に R G B W で表す。
std::string Corners(const Image& image)
{
    std::string result;
    for (const bool bottom : {false, true})
        for (const bool right : {false, true}) {
            const uint32_t x = image.size.width * (right ? 3 : 1) / 4, y = image.size.height * (bottom ? 3 : 1) / 4;
            const uint8_t* p = image.pixels.get() + size_t{y} * image.Stride() + size_t{x} * 4;
            const bool b = p[0] > 128, g = p[1] > 128, r = p[2] > 128;
            result += r && g && b ? 'W' : r && !g && !b ? 'R' : g && !r && !b ? 'G' : b && !r && !g ? 'B' : '?';
        }
    return result;
}

LoadError ReasonFor(std::span<const uint8_t> file)
{
    try {
        DecodeImage(file, {100, 100});
        return LoadError::None;
    } catch (const LoadFailure& e) {
        return e.Reason();
    }
}

} // namespace

TEST(DecodesEveryFormat)
{
    for (const GUID& container : {GUID_ContainerFormatJpeg, GUID_ContainerFormatPng, GUID_ContainerFormatBmp,
                                  GUID_ContainerFormatGif, GUID_ContainerFormatTiff}) {
        const auto file = MakeSample(container, 640, 320);
        const Image same = DecodeImage(file, {1000, 1000});
        CHECK(same.size == (Size{640, 320})); // 拡大しない
        CHECK_EQ(Corners(same), "RGBW");
        const Image smaller = DecodeImage(file, {100, 100});
        CHECK(smaller.size == (Size{100, 50}));
        CHECK(smaller.sourceSize == (Size{640, 320}));
        CHECK_EQ(Corners(smaller), "RGBW");
    }
}

TEST(AppliesOrientation)
{
    // EXIF の定義(0行目と0列目が、見た目のどの辺か)から求めた正解
    const char* expected[] = {"RGBW", "GRWB", "WBGR", "BWRG", "RBGW", "BRWG", "WGBR", "GWRB"};
    for (int o = 1; o <= 8; ++o) {
        const auto file = MakeJpeg(640, 320, static_cast<uint8_t>(o));
        const Image image = DecodeImage(file, {200, 50});
        CHECK_EQ(Corners(image), expected[o - 1]);
        CHECK(image.size == (o >= 5 ? Size{25, 50} : Size{100, 50}));
        CHECK(image.sourceSize == (o >= 5 ? Size{320, 640} : Size{640, 320}));
    }
    CHECK_EQ(Corners(DecodeImage(MakeJpeg(64, 32, 0), {100, 100})), "RGBW"); // 不正な値は回転なし
    CHECK_EQ(Corners(DecodeImage(MakeJpeg(64, 32, 9), {100, 100})), "RGBW");
}

TEST(ExtremeAspectRatio)
{
    CHECK(DecodeImage(MakeSample(GUID_ContainerFormatPng, 4000, 2), {100, 100}).size == (Size{100, 1}));
    CHECK(DecodeImage(MakeSample(GUID_ContainerFormatPng, 2, 4000), {100, 100}).size == (Size{1, 100}));
}

TEST(RejectsBrokenImages)
{
    CHECK(ReasonFor({}) == LoadError::BadImage);
    const std::vector<uint8_t> text(1000, 'x');
    CHECK(ReasonFor(text) == LoadError::BadImage);
    const auto png = MakeSample(GUID_ContainerFormatPng, 64, 64);
    CHECK(ReasonFor(std::span(png).first(40)) == LoadError::BadImage);
}

TEST(SurvivesDamagedImages)
{
    // 壊れ方によっては一部だけ表示できる。落ちないことだけを確かめる
    std::mt19937 random(1);
    for (const auto& original : {MakeJpeg(200, 100, 6), MakeSample(GUID_ContainerFormatPng, 200, 100),
                                 MakeSample(GUID_ContainerFormatGif, 200, 100), MakeSample(GUID_ContainerFormatTiff, 200, 100),
                                 MakeSample(GUID_ContainerFormatBmp, 200, 100)})
        for (int i = 0; i < 60; ++i) {
            auto damaged = original;
            for (int k = 0; k < 4; ++k) damaged[random() % damaged.size()] = static_cast<uint8_t>(random());
            if (i % 2) damaged.resize(random() % damaged.size());
            try {
                DecodeImage(damaged, {50, 50});
            } catch (const LoadFailure&) {
            } catch (const std::bad_alloc&) {
            }
        }
}

TEST(LoadsFileAndReportsReason)
{
    const TempFolder folder;
    CHECK(LoadImageFile(folder.Write(L"表紙.jpg", MakeJpeg(64, 32)), {32, 32}, {}).size == (Size{32, 16}));
    const auto reason = [](const std::wstring& path) {
        try {
            LoadImageFile(path, {32, 32}, {});
            return LoadError::None;
        } catch (const LoadFailure& e) {
            return e.Reason();
        }
    };
    CHECK(reason(folder.Path().wstring() + L"\\none.jpg") == LoadError::NotFound);
    CHECK(reason(folder.Write(L"empty.jpg")) == LoadError::BadImage);
    const std::wstring locked = folder.Write(L"locked.jpg", MakeJpeg(64, 32));
    const HANDLE file = CreateFileW(locked.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(reason(locked) == LoadError::InUse);
    CloseHandle(file);
}
