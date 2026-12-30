#include "platform/thumbnail.h"
#include "test.h"
#include "wait_until.h"

#include <algorithm>

using namespace iv;
using namespace iv::test;

namespace {

ThumbnailCache::ImagePtr Solid(Size size, uint32_t bgra)
{
    Image image;
    image.size = image.sourceSize = size;
    image.pixels = std::make_unique<uint8_t[]>(static_cast<size_t>(image.ByteCount()));
    std::fill_n(reinterpret_cast<uint32_t*>(image.pixels.get()), size_t{size.width} * size.height, bgra);
    return std::make_shared<const Image>(std::move(image));
}

} // namespace

TEST(ThumbnailFitsAndFillsTransparency)
{
    const Image opaque = MakeThumbnail(*Solid({400, 200}, 0xFF102030), {100, 100}, 0xFFFFFF);
    CHECK(opaque.size == (Size{100, 50}) && opaque.sourceSize == (Size{400, 200}));
    CHECK_EQ(*reinterpret_cast<const uint32_t*>(opaque.pixels.get()), 0xFF102030u);
    const Image clear = MakeThumbnail(*Solid({40, 20}, 0), {100, 100}, 0x203040);
    CHECK(clear.size == (Size{40, 20}));
    CHECK_EQ(*reinterpret_cast<const uint32_t*>(clear.pixels.get()), 0xFF203040u);
}

TEST(ThumbnailsAreMadeOnceAndReleased)
{
    int asked = 0;
    ThumbnailCache cache([] {}, 0);
    const auto source = [&](PageKey key) { ++asked; return key.folder == 3 ? nullptr : Solid({400, 200}, 0xFF000000 + uint32_t(key.page)); };
    const std::vector<PageKey> wanted{{1, 5}, {2, 6}, {3, 0}};
    cache.Update(wanted, {100, 100}, source);
    CHECK(WaitUntil([&] { cache.TakeFinished(); return cache.Find(1) && cache.Find(2); }));
    CHECK(!cache.Find(3)); // まだ展開されていない
    CHECK_EQ(cache.Bytes(), 2u * 100 * 50 * 4);
    asked = 0;
    cache.Update(wanted, {100, 100}, source);
    CHECK_EQ(asked, 1); // 足りないものだけを確かめる

    cache.Update({{1, 7}}, {100, 100}, source); // 代表画像が変わった。できるまで前のものを見せる
    CHECK(cache.Find(1) && !cache.Find(2));
    CHECK(WaitUntil([&] {
        cache.TakeFinished();
        return *reinterpret_cast<const uint32_t*>(cache.Find(1)->pixels.get()) == 0xFF000007;
    }));
    cache.Update({}, {100, 100}, source);
    CHECK_EQ(cache.Bytes(), 0u);
}

TEST(InvalidatedThumbnailIsRemade)
{
    const auto finished = std::make_shared<std::atomic<int>>(0);
    ThumbnailCache cache([finished] { ++*finished; }, 0);
    const auto source = [](uint8_t value) {
        auto image = std::make_shared<Image>();
        image->size = image->sourceSize = {8, 8};
        image->pixels = std::make_unique<uint8_t[]>(static_cast<size_t>(image->ByteCount()));
        std::fill_n(image->pixels.get(), image->ByteCount(), value);
        return image;
    };
    const auto update = [&](uint8_t value) { cache.Update({{1, 0}}, {4, 4}, [&](PageKey) { return source(value); }); };
    update(255);
    CHECK(WaitUntil([&] { return !cache.TakeFinished().empty(); }));
    const auto old = cache.Find(1);
    update(100);
    CHECK(cache.Find(1) == old && *finished == 1); // 同じページなら、作り直さない
    cache.Invalidate(1);
    CHECK(cache.Find(1) == old); // できるまでは、前のものを見せる
    update(100);
    CHECK(WaitUntil([&] { return !cache.TakeFinished().empty(); }));
    CHECK(cache.Find(1) != old);
}
