#include "core/copy_index.h"
#include "core/utf8.h"
#include "platform/copy_store.h"
#include "platform/handles.h"
#include "platform/image_shrinker.h"
#include "platform/win_error.h"
#include "sample_image.h"
#include "temp_folder.h"
#include "test.h"
#include "wait_until.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <thread>

using namespace iv;
using namespace iv::test;
using namespace std::chrono_literals;

namespace {

namespace fs = std::filesystem;

constexpr uint64_t kGb = 1ull << 30, kDay = 86400;
const std::string kNas = "\\\\nas\\写真";
const auto kIgnore = [] {};

struct Clock {
    std::shared_ptr<std::atomic<uint64_t>> now = std::make_shared<std::atomic<uint64_t>>(1000 * kDay), free = std::make_shared<std::atomic<uint64_t>>(100 * kGb);
};

CopyStore::Options OptionsFor(const fs::path& folder, const Clock& clock = {})
{
    CopyStore::Options options;
    options.folder = folder.wstring();
    options.cleanupDelay = std::chrono::hours(1); // クリーンアップを試すテストだけ、短くする
    options.now = [now = clock.now] { return now->load(); };
    options.freeSpace = [free = clock.free](const std::wstring&) { return std::optional(free->load()); };
    return options;
}

PageInfo Page(int number, uint64_t bytes = 100, uint64_t modified = 1, bool cloud = false) { return {std::to_string(number) + ".jpg", bytes, cloud, modified}; }
PageList List(std::vector<PageInfo> pages) { return std::make_shared<const std::vector<PageInfo>>(std::move(pages)); }
std::shared_ptr<const FileBytes> Bytes(const PageInfo& page, uint8_t value = 7) { return std::make_shared<const FileBytes>(static_cast<size_t>(page.bytes), value); }

// 保存場所から読んだことにする
void Read(const CopyStore& store, const std::string& path, const std::vector<PageInfo>& pages)
{
    const auto functions = store.Connect(Preloader::Functions{});
    for (const PageInfo& page : pages) functions.loaded(ToWide(path), page, Bytes(page));
}

bool Has(const CopyStore& store, const std::string& path, const PageInfo& page)
{
    const auto find = store.Connect(Preloader::Functions{}).copies(ToWide(path));
    return find && find(page);
}

void Fill(CopyStore& store, const std::string& path, const std::vector<PageInfo>& pages)
{
    store.SetListing(path, List(pages), true);
    Read(store, path, pages);
    CHECK(WaitUntil([&] { return store.Idle(); }));
}

std::vector<fs::path> Files(const fs::path& folder)
{
    for (;;) {
        std::vector<fs::path> files;
        try {
            if (fs::exists(folder))
                for (const auto& entry : fs::recursive_directory_iterator(folder))
                    if (entry.is_regular_file()) files.push_back(entry.path());
            return files;
        } catch (const fs::filesystem_error& e) { // 列挙の途中でフォルダーが消えたら、初めから数え直す
            if (e.code() != std::errc::no_such_file_or_directory) throw;
        }
    }
}

size_t CountImages(const fs::path& folder)
{
    return static_cast<size_t>(std::ranges::count_if(Files(folder), [](const fs::path& p) { return p.extension() == L".img"; }));
}

fs::path IndexFile(const fs::path& folder)
{
    for (const fs::path& file : Files(folder))
        if (file.filename() == L"index.txt") return file;
    return {};
}

std::string ReadText(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

void Append(const fs::path& path, std::string_view text) { std::ofstream(path, std::ios::binary | std::ios::app).write(text.data(), static_cast<std::streamsize>(text.size())); }

LoadError ReasonOf(const std::function<void()>& action)
{
    try {
        action();
    } catch (const LoadFailure& e) {
        return e.Reason();
    }
    return LoadError::None;
}

} // namespace

TEST(CopiesAreRestoredAfterRestart)
{
    const TempFolder temp;
    const auto folder = temp.Path() / L"new" / L"copies"; // なければ作る
    const std::vector<PageInfo> pages{Page(1), Page(2, 300), Page(3)};
    {
        CopyStore store(OptionsFor(folder), kIgnore);
        store.SetListing(kNas, List(pages), true);
        Read(store, kNas, {pages[0], pages[1]});
        CHECK(WaitUntil([&] { return store.Idle(); }));
        CHECK(store.Count() == 2 && store.Bytes() == 400 && store.State() == CopyStore::Status::Ok);
    }
    std::atomic<int> notified = 0;
    CopyStore store(OptionsFor(folder), [&] { ++notified; });
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(notified == 1 && store.TakeLoaded().size() == 1 && store.TakeLoaded().empty());
    const PageList listing = store.Listing("\\\\NAS\\写真\\"); // 書き方の違いはそろえる
    CHECK(listing && listing->size() == 3 && (*listing)[1].bytes == 300);
    CHECK(Has(store, kNas, pages[0]) && Has(store, kNas, pages[1]) && !Has(store, kNas, pages[2]));
    CHECK(!store.Listing("\\\\nas\\ほか"));
    const auto copy = store.Connect(Preloader::Functions{}).readCopy(ToWide(kNas), pages[1], {});
    CHECK(copy.bytes == *Bytes(pages[1]) && copy.original == Size{});
}

TEST(OnlyExternalOrCloudPagesAreCopied)
{
    const TempFolder temp;
    CopyStore store(OptionsFor(temp.Path() / L"copies"), kIgnore);
    const std::string local = "C:\\写真", cloud = "C:\\OneDrive";
    store.SetListing(local, List({Page(1)}), false);
    Read(store, local, {Page(1)});
    store.SetListing(cloud, List({Page(1), Page(2, 100, 1, true)}), false);
    Read(store, cloud, {Page(1), Page(2, 100, 1, true)});
    Read(store, "\\\\nas\\知らない", {Page(1)});
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(store.Count() == 1 && Has(store, cloud, Page(2)) && !Has(store, local, Page(1)));
}

TEST(ChangedSourceReplacesCopy)
{
    const TempFolder temp;
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    Fill(store, kNas, {Page(1), Page(2), Page(3)});
    const PageInfo updated = Page(2, 100, 9);
    store.SetListing(kNas, List({Page(1), updated}), true); // 2 は更新され、3 は消えた
    CHECK(!Has(store, kNas, updated)); // 古い複製は、更新後のページには使わない
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(store.Count() == 1 && CountImages(temp.Path()) == 1);
    Read(store, kNas, {updated});
    CHECK(WaitUntil([&] { return Has(store, kNas, updated); }));
    // 一覧を取った後に大きさが変わったものは、複製しない
    store.Connect(Preloader::Functions{}).loaded(ToWide(kNas), Page(1, 100, 5), Bytes(Page(1, 50)));
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(Has(store, kNas, Page(1)));
}

TEST(CopiesOfDeletedImagesAreRemoved)
{
    const TempFolder temp;
    {
        CopyStore store(OptionsFor(temp.Path()), kIgnore);
        Fill(store, kNas, {Page(1), Page(2), Page(3)});
        store.ReplaceListing(kNas, List({Page(2)}));
        CHECK_EQ(store.Listing(kNas)->size(), 1u);
        store.ReplaceListing("\\\\nas\\知らない", List({Page(1)})); // 複製していないフォルダーは、記録しない
        CHECK(!store.Listing("\\\\nas\\知らない"));
        CHECK(WaitUntil([&] { return store.Idle(); }));
        CHECK(!Has(store, kNas, Page(1)) && Has(store, kNas, Page(2)) && CountImages(temp.Path()) == 1);
        store.ReplaceListing(kNas, List({})); // すべて消した
        CHECK(WaitUntil([&] { return store.Idle(); }));
        CHECK(store.Count() == 0 && CountImages(temp.Path()) == 0);
    }
    CopyStore store(OptionsFor(temp.Path()), kIgnore); // 次に起動したときも、元に戻らない
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(store.Count() == 0 && (!store.Listing(kNas) || store.Listing(kNas)->empty()));
}

TEST(InterruptedCopyIsDiscarded)
{
    // 記録した後、書いている途中で強制終了した
    const TempFolder temp;
    { CopyStore store(OptionsFor(temp.Path()), kIgnore); Fill(store, kNas, {Page(1), Page(2), Page(3), Page(4)}); }
    const fs::path index = IndexFile(temp.Path()), folder = index.parent_path();
    Append(index, FormatCopy({5, "5.jpg", 100, 1, 100, {}}) + "copy\t6\t6.jp");
    std::ofstream(folder / L"5.img.tmp") << "half";
    fs::resize_file(folder / L"2.img", 40);
    fs::remove(folder / L"3.img");
    std::ofstream(folder / L"99.img") << "記録にないファイル";

    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(Has(store, kNas, Page(1)) && Has(store, kNas, Page(4)) && store.Count() == 2 && store.Bytes() == 200);
    CHECK(!fs::exists(folder / L"5.img.tmp") && !fs::exists(folder / L"2.img"));
    Fill(store, kNas, {Page(1), Page(2), Page(3), Page(4), Page(5)}); // 途切れた記録の後にも、書き足せる
    CHECK_EQ(store.Count(), 5u);
    CHECK(fs::exists(folder / L"99.img"));
    const ParsedIndex parsed = ParseIndex(ReadText(index));
    CHECK(parsed.status == StateStatus::Ok && parsed.index.copies.size() == 5);
}

TEST(DamagedIndexIsKeptAside)
{
    const TempFolder temp;
    { CopyStore store(OptionsFor(temp.Path()), kIgnore); Fill(store, kNas, {Page(1)}); }
    const fs::path index = IndexFile(temp.Path());
    std::ofstream(index, std::ios::binary) << "broken";
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(!store.Listing(kNas) && ReadText(index.parent_path() / L"index.damaged.txt") == "broken");
    Fill(store, kNas, {Page(1)});
    CHECK(Has(store, kNas, Page(1)) && fs::exists(index.parent_path() / L"1.img") && fs::exists(index.parent_path() / L"2.img")); // 前のファイルに上書きしない
}

TEST(NewerIndexIsNotTouched)
{
    const TempFolder temp;
    { CopyStore store(OptionsFor(temp.Path()), kIgnore); Fill(store, kNas, {Page(1)}); }
    const fs::path index = IndexFile(temp.Path());
    std::string text = ReadText(index);
    text.replace(text.find(" 1\n"), 3, " 9\n");
    std::ofstream(index, std::ios::binary) << text;
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    Fill(store, kNas, {Page(1), Page(2)});
    CHECK(store.Count() == 0 && ReadText(index) == text && CountImages(temp.Path()) == 1);
}

TEST(CleanupRemovesOnlyRecordedCopies)
{
    const TempFolder temp;
    const Clock clock;
    const std::string old = "\\\\nas\\古い";
    {
        CopyStore store(OptionsFor(temp.Path(), clock), kIgnore);
        Fill(store, old, {Page(1), Page(2)});
        *clock.now += 10 * kDay;
        Fill(store, kNas, {Page(1), Page(2), Page(3)});
    }
    fs::path oldFolder;
    for (const fs::path& file : Files(temp.Path()))
        if (file.filename() == L"index.txt" && ParseIndex(ReadText(file)).index.path == old) oldFolder = file.parent_path();
    std::ofstream(oldFolder / L"利用者のファイル.txt") << "x";
    std::ofstream(temp.Path() / L"ほか.jpg") << "x";
    *clock.now += 5 * kDay; // 古いほうだけ、14日を過ぎた
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    options.cleanupDelay = 0ms;
    options.capacity = 250;
    CopyStore store(options, kIgnore);
    CHECK(WaitUntil([&] { return store.Idle() && store.Bytes() == 200; })); // 期限切れの後、容量を超えた分も消す
    CHECK(!store.Listing(old) && store.Listing(kNas) && store.Count() == 2);
    CHECK(fs::exists(oldFolder / L"利用者のファイル.txt") && !fs::exists(oldFolder / L"index.txt") && fs::exists(temp.Path() / L"ほか.jpg"));
    CHECK_EQ(CountImages(temp.Path()), 2u);
}

TEST(LinkedFolderIsNotFollowed)
{
    // 複製先のフォルダーが、別の場所へのリンクに置き換えられていた
    const TempFolder temp, other;
    const Clock clock;
    { CopyStore store(OptionsFor(temp.Path(), clock), kIgnore); Fill(store, kNas, {Page(1), Page(2)}); }
    const fs::path folder = IndexFile(temp.Path()).parent_path(), moved = other.Path() / L"大切";
    fs::rename(folder, moved);
    const std::wstring command = L"cmd /c mklink /J \"" + folder.wstring() + L"\" \"" + moved.wstring() + L"\" >nul";
    CHECK(_wsystem(command.c_str()) == 0);
    *clock.now += 100 * kDay;
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    options.cleanupDelay = 0ms;
    {
        CopyStore store(options, kIgnore);
        CHECK(WaitUntil([&] { return store.Idle(); }));
        Fill(store, kNas, {Page(1), Page(2), Page(3)});
        CHECK_EQ(store.Count(), 0u);
    }
    CHECK_EQ(CountImages(moved), 2u);
    fs::remove(folder); // リンクだけを消す
}

TEST(CopyInUseIsRemovedLater)
{
    const TempFolder temp;
    const Clock clock;
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    options.cleanupDelay = options.cleanupInterval = 20ms;
    CopyStore store(options, kIgnore);
    Fill(store, kNas, {Page(1), Page(2)});
    {
        const UniqueHandle lock(CreateFileW((IndexFile(temp.Path()).parent_path() / L"1.img").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(static_cast<bool>(lock));
        *clock.now += 30 * kDay;
        // 消せない1枚目も、試す間だけ外れる。数だけを待つと、その途中を見ることがある
        CHECK(WaitUntil([&] { return store.Count() == 1 && !Has(store, kNas, Page(2)) && Has(store, kNas, Page(1)); }));
    }
    CHECK(WaitUntil([&] { return store.Count() == 0 && Files(temp.Path()).empty(); }));
}

// 期限は、利用者が最後に見た日時から数える。先読みや一覧の確認では延ばさない
TEST(OnlyViewingExtendsRetention)
{
    const TempFolder temp;
    const Clock clock;
    const std::string viewed = "\\\\nas\\viewed", preloaded = "\\\\nas\\preloaded";
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    {
        CopyStore store(options, kIgnore);
        Fill(store, viewed, {Page(1)});
        Fill(store, preloaded, {Page(1)});
        *clock.now += 10 * kDay;
        store.Touch(viewed);
        Fill(store, preloaded, {Page(1), Page(2)}); // 新しいページを、先読みで複製した
        CHECK_EQ(store.Count(), 3u);
    }
    *clock.now += 5 * kDay;
    options.cleanupDelay = 0ms;
    CopyStore store(options, kIgnore);
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 1; }));
    CHECK(Has(store, viewed, Page(1)));
}

// 記録を読み終える前に、一覧の確認が終わったり、フォルダーを開いたりした場合
TEST(AccessBeforeLoadIsCountedCorrectly)
{
    const TempFolder temp;
    const Clock clock;
    const std::string viewed = "\\\\nas\\viewed", unlisted = "\\\\nas\\unlisted", checked = "\\\\nas\\checked";
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    {
        CopyStore store(options, kIgnore);
        for (const std::string& path : {viewed, unlisted, checked}) Fill(store, path, {Page(1)});
    }
    *clock.now += 10 * kDay;
    {
        CopyStore::Options waiting = options;
        waiting.waitForSettings = true;
        CopyStore store(waiting, kIgnore);
        store.SetListing(viewed, List({Page(1)}), true);
        store.SetListing(checked, List({Page(1)}), true);
        store.Touch(viewed);
        store.Touch(unlisted); // 保存場所の確認より先に開いた
        store.Configure({options.folder, true, options.capacity, options.keep, false, {}});
        CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 3; }));
    }
    *clock.now += 5 * kDay;
    options.cleanupDelay = 0ms;
    CopyStore store(options, kIgnore);
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() <= 2; }));
    CHECK(Has(store, viewed, Page(1)) && Has(store, unlisted, Page(1)) && !Has(store, checked, Page(1)));
}

TEST(CapacityRemovesOlderFolders)
{
    const TempFolder temp;
    const Clock clock;
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    options.capacity = 500;
    CopyStore store(options, kIgnore);
    Fill(store, "\\\\nas\\1", {Page(1), Page(2)});
    *clock.now += kDay;
    Fill(store, "\\\\nas\\2", {Page(1), Page(2)});
    *clock.now += kDay;
    Fill(store, "\\\\nas\\3", {Page(1), Page(2), Page(3)});
    CHECK(store.Bytes() <= 500 && Has(store, "\\\\nas\\3", Page(3)) && Has(store, "\\\\nas\\2", Page(1)) && !Has(store, "\\\\nas\\1", Page(1)));
    *clock.now += kDay;
    store.Touch("\\\\nas\\2"); // 見たので、3 より新しくなる
    Fill(store, "\\\\nas\\2", {Page(1), Page(2), Page(3), Page(4), Page(5), Page(6)});
    CHECK(store.Bytes() == 500 && !Has(store, "\\\\nas\\3", Page(1)) && !Has(store, "\\\\nas\\2", Page(6))); // 自分の複製は消さず、入らない分をあきらめる
}

TEST(LowRatedCopiesMakeRoomFirst)
{
    const TempFolder temp;
    const Clock clock;
    const std::string high = "\\\\nas\\high", low = "\\\\nas\\low", middle = "\\\\nas\\middle", other = "\\\\nas\\other";
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    options.capacity = 400;
    CopyStore store(options, kIgnore);
    store.SetRatings({{PathKey(high), 5}, {PathKey(low), 1}, {PathKey(middle), 3}});
    for (const std::string& path : {high, low}) {
        Fill(store, path, {Page(1), Page(2)});
        *clock.now += kDay;
    }
    Fill(store, middle, {Page(1), Page(2)}); // 一番古い high ではなく、評価の低い low を消す
    CHECK(Has(store, high, Page(1)) && Has(store, high, Page(2)) && Has(store, middle, Page(2)) && !Has(store, low, Page(1)) && store.Bytes() == 400);
    *clock.now += kDay;
    Fill(store, other, {Page(1)}); // 評価がないので、ほかを消してまでは複製しない
    CHECK(!Has(store, other, Page(1)) && store.Bytes() == 400);
    store.Touch(middle);
    store.SetRatings({{PathKey(other), 4}});
    Fill(store, other, {Page(1)}); // 評価は低いが、開いている middle は消さない
    CHECK(!Has(store, other, Page(1)) && Has(store, middle, Page(1)));
    store.Touch(high);
    store.SetRatings({{PathKey(middle), 0}});
    Fill(store, other, {Page(1)});
    CHECK(Has(store, other, Page(1)) && Has(store, high, Page(1)) && store.Bytes() <= 400);
}

TEST(HighRatedCopiesAreKeptAfterRetention)
{
    const TempFolder temp;
    const Clock clock;
    const std::string high = "\\\\nas\\high", low = "\\\\nas\\low";
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    {
        CopyStore store(options, kIgnore);
        for (const std::string& path : {high, low}) Fill(store, path, {Page(1)});
    }
    *clock.now += 20 * kDay;
    options.cleanupDelay = 0ms;
    options.waitForSettings = true;
    CopyStore store(options, kIgnore);
    store.SetRatings({{PathKey(high), 4}, {PathKey(low), 3}});
    CopyStore::Settings settings{options.folder, true, options.capacity, options.keep, false, {}, {1920, 1080}, 4};
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 1; }));
    CHECK(Has(store, high, Page(1)));
    settings.keepRating = 5;
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 0; }));
}

TEST(LowDiskSpaceStopsAndResumesCopying)
{
    const TempFolder temp;
    const Clock clock;
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    options.retryInterval = 20ms;
    std::atomic<int> notified = 0;
    CopyStore store(options, [&] { ++notified; });
    Fill(store, kNas, {Page(1), Page(2), Page(3)});
    CHECK_EQ(notified.load(), 0);
    *clock.free = 5 * kGb - 1;
    Fill(store, "\\\\nas\\2", {Page(1)});
    CHECK(store.State() == CopyStore::Status::LowSpace && notified == 1 && store.Count() == 3);
    CHECK(Has(store, kNas, Page(1))); // 今ある複製は使う
    *clock.free = 6 * kGb;
    CHECK(WaitUntil([&] { return store.State() == CopyStore::Status::Ok; }));
    Read(store, "\\\\nas\\2", {Page(1)});
    CHECK(WaitUntil([&] { return store.Count() == 4; }));
}

TEST(UnavailableCopyFolderIsRetried)
{
    const TempFolder temp;
    const fs::path folder = temp.Path() / L"copies";
    std::ofstream(folder) << "フォルダーではない";
    CopyStore::Options options = OptionsFor(folder);
    options.retryInterval = 20ms;
    CopyStore store(options, kIgnore);
    Fill(store, kNas, {Page(1)});
    CHECK(store.State() == CopyStore::Status::Unavailable && store.Count() == 0);
    fs::remove(folder);
    CHECK(WaitUntil([&] { return store.State() == CopyStore::Status::Ok; }));
    Fill(store, kNas, {Page(1)});
    CHECK_EQ(store.Count(), 1u);
}

TEST(CopyStoreClosesQuicklyWithQueuedWrites)
{
    const TempFolder temp;
    std::vector<PageInfo> pages;
    for (int i = 0; i < 100; ++i) pages.push_back(Page(i, 1 << 20));
    const auto start = std::chrono::steady_clock::now();
    {
        CopyStore store(OptionsFor(temp.Path()), kIgnore);
        store.SetListing(kNas, List(pages), true);
        Read(store, kNas, pages);
    }
    CHECK(std::chrono::steady_clock::now() - start < 3s);
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK_EQ(store.Count(), CountImages(temp.Path())); // 記録にないファイルも、ファイルのない記録も残らない
}

TEST(ShrunkCopyKeepsLook)
{
    const ComScope com;
    const std::vector<uint8_t> file = MakeJpeg(3000, 2000, 6); // 90度回して表示する。表示上は 2000x3000
    const auto shrunk = ShrinkImage(file, {1920, 1080});
    CHECK(shrunk && shrunk->original == Size(2000, 3000) && MeasureImage(shrunk->bytes) == Size(720, 1080));
    if (!shrunk) return;
    const Image before = DecodeImage(file, {720, 1080}), after = DecodeImage(shrunk->bytes, {720, 1080});
    int worst = 0;
    for (const auto& [x, y] : {std::pair{100, 100}, {600, 100}, {100, 1000}, {600, 1000}})
        for (int c = 0; c < 3; ++c) {
            const size_t at = (static_cast<size_t>(y) * 720 + static_cast<size_t>(x)) * 4 + static_cast<size_t>(c);
            worst = std::max(worst, std::abs(before.pixels[at] - after.pixels[at]));
        }
    CHECK(worst <= 4);
}

TEST(OnlyLargeJpegAndPngAreShrunk)
{
    const ComScope com;
    CHECK(!ShrinkImage(MakeJpeg(1920, 1080), {1920, 1080}));
    CHECK(!ShrinkImage(MakeSample(GUID_ContainerFormatBmp, 3000, 2000), {1920, 1080}));
    const auto png = ShrinkImage(MakeSample(GUID_ContainerFormatPng, 3000, 2000), {1920, 1080});
    if (png) CHECK(png->original == Size(3000, 2000) && MeasureImage(png->bytes) == Size(1620, 1080) && png->bytes[1] == 'P');
    CHECK(ReasonOf([] { ShrinkImage(std::vector<uint8_t>{1, 2, 3}, {1920, 1080}); }) == LoadError::BadImage);
}

TEST(TransparentPngStaysTransparent)
{
    const ComScope com;
    using Microsoft::WRL::ComPtr;
    constexpr UINT kWidth = 2400, kHeight = 1600;
    std::vector<uint8_t> pixels(size_t{kWidth} * kHeight * 4);
    uint32_t noise = 1;
    for (size_t i = 0; i < pixels.size(); i += 4) { // 縮めると必ず小さくなるように、細かい模様にする
        noise = noise * 1664525 + 1013904223;
        const bool left = i / 4 % kWidth < kWidth / 2;
        for (size_t c = 0; c < 3; ++c) pixels[i + c] = static_cast<uint8_t>(noise >> (8 + 8 * c));
        pixels[i + 3] = left ? 0 : 255;
    }
    ComPtr<IWICImagingFactory> factory;
    Ok(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    ComPtr<IStream> stream;
    Ok(CreateStreamOnHGlobal(nullptr, TRUE, &stream));
    ComPtr<IWICBitmapEncoder> encoder;
    Ok(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder));
    Ok(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    Ok(encoder->CreateNewFrame(&frame, nullptr));
    Ok(frame->Initialize(nullptr));
    Ok(frame->SetSize(kWidth, kHeight));
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    Ok(frame->SetPixelFormat(&format));
    Ok(frame->WritePixels(kHeight, kWidth * 4, static_cast<UINT>(pixels.size()), pixels.data()));
    Ok(frame->Commit());
    Ok(encoder->Commit());
    HGLOBAL memory = nullptr;
    Ok(GetHGlobalFromStream(stream.Get(), &memory));
    STATSTG stat{};
    Ok(stream->Stat(&stat, STATFLAG_NONAME));
    const auto* data = static_cast<const uint8_t*>(GlobalLock(memory));
    const std::vector<uint8_t> file(data, data + stat.cbSize.QuadPart);
    GlobalUnlock(memory);

    const auto shrunk = ShrinkImage(file, {1920, 1080});
    CHECK(shrunk && shrunk->bytes.size() < file.size());
    if (!shrunk) return;
    const Image image = DecodeImage(shrunk->bytes, {1620, 1080});
    CHECK(image.size == Size(1620, 1080));
    const size_t row = size_t{500} * 1620;
    CHECK(image.pixels[(row + 100) * 4 + 3] == 0 && image.pixels[(row + 1500) * 4 + 3] == 255);
}

TEST(ShrinkingStoresSmallerCopy)
{
    const TempFolder temp;
    const ComScope com;
    CopyStore::Options options = OptionsFor(temp.Path());
    options.shrink = true;
    const std::vector<uint8_t> large = MakeJpeg(3000, 2000), little = MakeJpeg(300, 200);
    const std::vector<PageInfo> pages{Page(1, large.size()), Page(2, little.size()), Page(3, 50)};
    const auto put = [&](CopyStore& store) {
        store.SetListing(kNas, List(pages), true);
        const auto functions = store.Connect(Preloader::Functions{});
        functions.loaded(ToWide(kNas), pages[0], std::make_shared<const FileBytes>(large.begin(), large.end()));
        functions.loaded(ToWide(kNas), pages[1], std::make_shared<const FileBytes>(little.begin(), little.end()));
        functions.loaded(ToWide(kNas), pages[2], Bytes(pages[2])); // 画像として開けないものは、そのまま複製する
        CHECK(WaitUntil([&] { return store.Idle(); }));
    };
    { CopyStore store(options, kIgnore); put(store); }
    CopyStore store(options, kIgnore);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK_EQ(store.Count(), 3u);
    const auto functions = store.Connect(Preloader::Functions{});
    const auto copy = functions.readCopy(ToWide(kNas), pages[0], {});
    CHECK(copy.original == Size(3000, 2000) && MeasureImage(copy.bytes) == Size(1620, 1080) && copy.bytes.size() < large.size());
    CHECK(functions.readCopy(ToWide(kNas), pages[1], {}).original == Size{});
    CHECK(functions.readCopy(ToWide(kNas), pages[2], {}).bytes.size() == 50);
}

// 不具合: 保存場所が複製先より速いと、書き込みを待つ分があふれ、一部のページしか複製されなかった
TEST(FastSourceIsCopiedCompletely)
{
    const TempFolder temp;
    CopyStore::Options options = OptionsFor(temp.Path());
    options.roomTimeout = 60s; // ディスクの速さによらず、空くまで待つことを確かめる
    CopyStore store(options, kIgnore);
    constexpr int kPages = 240, kThreads = 4;
    std::vector<PageInfo> pages;
    for (int i = 0; i < kPages; ++i) pages.push_back(Page(i, 1 << 20));
    store.SetListing(kNas, List(pages), true);
    const auto bytes = Bytes(pages[0]);
    const auto functions = store.Connect(Preloader::Functions{});
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back([&, t] { for (int i = t; i < kPages; i += kThreads) functions.loaded(ToWide(kNas), pages[static_cast<size_t>(i)], bytes); });
    }
    CHECK(WaitUntil([&] { return store.Idle(); }, 60s));
    CHECK_EQ(store.Count(), size_t{kPages});
}

namespace {

CopyStore::Settings SettingsFor(const fs::path& folder)
{
    CopyStore::Settings settings;
    settings.folder = folder.wstring();
    settings.capacity = 50 * kGb;
    settings.keep = std::chrono::hours(24 * 14);
    return settings;
}

} // namespace

TEST(DisabledCopyingKeepsExistingCopies)
{
    const TempFolder temp;
    const Clock clock;
    CopyStore store(OptionsFor(temp.Path(), clock), kIgnore);
    Fill(store, kNas, {Page(1), Page(2)});
    CopyStore::Settings settings = SettingsFor(temp.Path());
    settings.enabled = false;
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    Fill(store, kNas, {Page(1), Page(2, 100, 9), Page(3)}); // 2 は更新された
    Fill(store, "\\\\nas\\新しい", {Page(1)});
    CHECK(store.Count() == 1 && Has(store, kNas, Page(1)) && CountImages(temp.Path()) == 1);
    CHECK_EQ(Files(temp.Path()).size(), 2u); // 新しいフォルダーの記録も作らない

    settings.enabled = true;
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    Read(store, "\\\\nas\\新しい", {Page(1)}); // 開き直さなくても、次に読んだときに複製する
    CHECK(WaitUntil([&] { return store.Count() == 2; }));

    settings.enabled = false;
    *clock.now += 15 * kDay;
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Count() == 0 && CountImages(temp.Path()) == 0; })); // 期限が来たら消す
}

TEST(SmallerLimitsRemoveCopiesWithoutRestart)
{
    const TempFolder temp;
    const Clock clock;
    CopyStore store(OptionsFor(temp.Path(), clock), kIgnore);
    Fill(store, "\\\\nas\\1", {Page(1), Page(2)});
    *clock.now += 3 * kDay;
    Fill(store, "\\\\nas\\2", {Page(1), Page(2), Page(3)});
    CopyStore::Settings settings = SettingsFor(temp.Path());
    settings.capacity = 400;
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Idle() && store.Bytes() == 400; }));
    CHECK(Has(store, "\\\\nas\\2", Page(1)));
    settings.keep = std::chrono::hours(48);
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Idle() && store.Bytes() == 300; }));
    CHECK(!store.Listing("\\\\nas\\1") || !Has(store, "\\\\nas\\1", Page(2)));
}

TEST(ChangedFolderStartsEmptyAndClearsOldOne)
{
    const TempFolder temp;
    const fs::path before = temp.Path() / L"前", after = temp.Path() / L"後";
    { CopyStore store(OptionsFor(before), kIgnore); Fill(store, "\\\\nas\\見ていない", {Page(1)}); }
    std::atomic<int> notified = 0;
    CopyStore store(OptionsFor(before), [&] { ++notified; });
    Fill(store, kNas, {Page(1), Page(2)});
    std::ofstream(before / L"利用者.jpg") << "x";
    std::ofstream(IndexFile(before).parent_path() / L"利用者.txt") << "x";
    const auto functions = store.Connect(Preloader::Functions{}); // 先に渡した関数も、新しい場所を使う
    CopyStore::Settings settings = SettingsFor(after);
    settings.oldFolders = {before.wstring()};
    store.Configure(settings);
    std::vector<std::wstring> cleared;
    CHECK(WaitUntil([&] {
        if (cleared.empty()) cleared = store.TakeCleared();
        return !cleared.empty();
    }));
    CHECK(cleared == std::vector{before.wstring()});
    CHECK(CountImages(before) == 0 && IndexFile(before).empty() && Files(before).size() == 2); // 利用者のファイルは残す
    CHECK(store.Count() == 0 && !Has(store, kNas, Page(1)) && !store.Listing("\\\\nas\\見ていない") && store.Listing(kNas));
    functions.loaded(ToWide(kNas), Page(1), Bytes(Page(1)));
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 1; }));
    CHECK_EQ(CountImages(after), 1u);
}

TEST(OldFolderIsClearedAfterRestart)
{
    // 消し終える前に終了した。使用中のものは、次のクリーンアップで消す
    const TempFolder temp;
    const fs::path before = temp.Path() / L"前";
    { CopyStore store(OptionsFor(before), kIgnore); Fill(store, kNas, {Page(1), Page(2)}); }
    CopyStore::Options options = OptionsFor(temp.Path() / L"後");
    options.oldFolders = {before.wstring(), (temp.Path() / L"ない").wstring()};
    options.cleanupDelay = options.cleanupInterval = 20ms;
    UniqueHandle lock(CreateFileW((IndexFile(before).parent_path() / L"1.img").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    CHECK(static_cast<bool>(lock));
    CopyStore store(options, kIgnore);
    std::vector<std::wstring> cleared;
    const auto clear = [&](size_t count) {
        return WaitUntil([&] {
            std::ranges::move(store.TakeCleared(), std::back_inserter(cleared));
            return cleared.size() == count;
        });
    };
    CHECK(clear(1) && cleared[0].ends_with(L"ない"));
    CHECK(CountImages(before) == 1 && !IndexFile(before).empty()); // 記録は、消し終えるまで残す
    lock = {};
    CHECK(clear(2) && Files(before).empty());
}

TEST(CurrentFolderIsNotClearedAsOldOne)
{
    // 同じ場所を、リンクで別の書き方にした
    const TempFolder temp;
    const fs::path folder = temp.Path() / L"copies", link = temp.Path() / L"link";
    fs::create_directories(folder);
    CHECK(_wsystem((L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + folder.wstring() + L"\" >nul").c_str()) == 0);
    CopyStore store(OptionsFor(folder), kIgnore);
    Fill(store, kNas, {Page(1)});
    CopyStore::Settings settings = SettingsFor(link);
    settings.oldFolders = {folder.wstring()};
    store.Configure(settings);
    CHECK(WaitUntil([&] { return !store.TakeCleared().empty(); }));
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 1; })); // 前の記録を、そのまま引き継ぐ
    CHECK_EQ(CountImages(folder), 1u);
    fs::remove(link);
}

TEST(CopyingWaitsForSettings)
{
    const TempFolder temp;
    CopyStore::Options options = OptionsFor(temp.Path() / L"既定");
    options.waitForSettings = true;
    CopyStore store(options, kIgnore);
    store.SetListing(kNas, List({Page(1)}), true);
    Read(store, kNas, {Page(1)});
    CHECK(!store.Idle());
    store.Configure(SettingsFor(temp.Path() / L"選んだ"));
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 1; }));
    CHECK(CountImages(temp.Path() / L"選んだ") == 1 && !fs::exists(temp.Path() / L"既定"));
}

TEST(ShrinkSizeIsChangedWithoutRestart)
{
    const TempFolder temp;
    const ComScope com;
    const auto jpeg = MakeJpeg(3840, 2160);
    const auto image = std::make_shared<const FileBytes>(jpeg.begin(), jpeg.end());
    const PageInfo page = Page(1, image->size());
    CopyStore::Settings settings = SettingsFor(temp.Path());
    settings.shrink = true;
    settings.shrinkSize = {1280, 1280};
    const auto apply = [&](CopyStore& store, Size size) { // 大きさを変えてから、元の画像を読む
        settings.shrinkSize = size;
        store.Configure(settings);
        CHECK(WaitUntil([&] { return store.Idle(); }));
        store.SetListing(kNas, List({page}), true);
        const auto functions = store.Connect(Preloader::Functions{});
        functions.loaded(ToWide(kNas), page, image);
        CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 1; }));
        return MeasureImage(functions.readCopy(ToWide(kNas), page, {}).bytes);
    };
    {
        CopyStore store(OptionsFor(temp.Path()), kIgnore);
        CHECK(apply(store, {1280, 1280}) == Size(1280, 720));
        CHECK(apply(store, {2560, 1440}) == Size(2560, 1440)); // 大きくしたら、作り直す
        CHECK(apply(store, {1920, 1080}) == Size(2560, 1440)); // 小さくしたら、前のものを使い続ける
    }
    CopyStore store(OptionsFor(temp.Path()), kIgnore); // 前の起動で作ったものも、大きさを調べて比べる
    CHECK(apply(store, {2560, 1440}) == Size(2560, 1440) && fs::exists(IndexFile(temp.Path()).parent_path() / L"2.img"));
    CHECK(apply(store, {3000, 3000}) == Size(3000, 1688) && CountImages(temp.Path()) == 1);
    CHECK(apply(store, {3840, 2160}) == Size(3840, 2160) && store.Bytes() == image->size()); // 縮める必要がなければ、元のまま
}

TEST(ShrinkingIsSwitchedWithoutRestart)
{
    const TempFolder temp;
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    CopyStore::Settings settings = SettingsFor(temp.Path());
    settings.shrink = true;
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    const auto jpeg = MakeJpeg(3840, 2160);
    const auto image = std::make_shared<const FileBytes>(jpeg.begin(), jpeg.end());
    const PageInfo page = Page(1, image->size());
    store.SetListing(kNas, List({page}), true);
    store.Connect(Preloader::Functions{}).loaded(ToWide(kNas), page, image);
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 1; }));
    const auto functions = store.Connect(Preloader::Functions{});
    CHECK((functions.readCopy(ToWide(kNas), page, {}).original == Size{3840, 2160}));

    settings.shrink = false;
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(Has(store, kNas, page)); // 縮小をやめても、縮小版は使い続ける
    functions.loaded(ToWide(kNas), page, image); // 元の画像を読む機会があれば、置き換える
    CHECK(WaitUntil([&] { return store.Idle() && functions.readCopy(ToWide(kNas), page, {}).original == Size{}; }));
    CHECK(store.Count() == 1 && store.Bytes() == image->size() && CountImages(temp.Path()) == 1);
}

namespace {

UniqueHandle Hold(const fs::path& file) { return UniqueHandle(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)); }

// count 件の複製を、記録も含めて直接書く。CopyStore に任せると、低い優先度で1件ずつ書くので時間がかかる
void WriteCopies(const fs::path& root, const std::string& path, int count)
{
    { CopyStore store(OptionsFor(root), kIgnore); Fill(store, path, {Page(1)}); }
    for (const fs::path& file : Files(root)) {
        if (file.filename() != L"index.txt") continue;
        CopyIndex index = ParseIndex(ReadText(file)).index;
        if (index.path != path) continue;
        for (int i = 2; i <= count; ++i) {
            const PageInfo page = Page(i);
            index.pages.push_back(page);
            index.copies.push_back({static_cast<uint64_t>(i), page.name, page.bytes, page.modified, page.bytes, {}});
            std::ofstream(file.parent_path() / (std::to_string(i) + ".img"), std::ios::binary) << std::string(static_cast<size_t>(page.bytes), 'x');
        }
        std::ofstream(file, std::ios::binary) << FormatIndex(index);
    }
}

bool Cleared(const CopyStore& store) { return store.Idle() && !store.Used().clearing; }

} // namespace

TEST(AllCopiesAreCleared)
{
    const TempFolder temp;
    const std::string disconnected = "\\\\nas\\切断中";
    { CopyStore store(OptionsFor(temp.Path()), kIgnore); Fill(store, disconnected, {Page(1)}); }
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    Fill(store, kNas, {Page(1), Page(2, 300)});
    Fill(store, "\\\\nas\\2", {Page(1)});
    CopyStore::Storage used = store.Used();
    CHECK(used.counted && !used.clearing && used.count == 4 && used.bytes == 600);
    std::ofstream(temp.Path() / L"利用者.jpg") << "x";
    std::ofstream(IndexFile(temp.Path()).parent_path() / L"利用者.txt") << "x";

    store.Clear();
    CHECK(WaitUntil([&] { return Cleared(store); }));
    used = store.Used();
    CHECK(used.counted && used.count == 0 && used.bytes == 0 && used.left == 0 && !used.failed);
    CHECK_EQ(Files(temp.Path()).size(), 2u); // 利用者のファイルだけが残る
    CHECK(store.Listing(kNas) && !Has(store, kNas, Page(1)));

    store.Clear(); // 1件もなくても終わる
    CHECK(WaitUntil([&] { return Cleared(store); }));
}

TEST(ClearedFoldersAreCopiedAfterReopening)
{
    const TempFolder temp;
    const std::string unread = "\\\\nas\\前回の分";
    { CopyStore store(OptionsFor(temp.Path()), kIgnore); Fill(store, unread, {Page(1)}); }
    {
        CopyStore store(OptionsFor(temp.Path()), kIgnore);
        Fill(store, kNas, {Page(1), Page(2)});
        store.Clear();
        CHECK(WaitUntil([&] { return Cleared(store); }));
        Fill(store, kNas, {Page(1), Page(2), Page(3)}); // 確かめ直しと先読みだけでは、戻らない
        Fill(store, unread, {Page(1)});
        CHECK(store.Used().count == 0 && Files(temp.Path()).empty());
        Fill(store, "\\\\nas\\新しい", {Page(1)}); // 後から加えたものは、複製する
        CHECK_EQ(store.Count(), 1u);
        store.Touch(kNas);
        Read(store, kNas, {Page(1), Page(2)});
        CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 3; }));
        Read(store, unread, {Page(1)});
        CHECK(WaitUntil([&] { return store.Idle(); }));
        CHECK_EQ(store.Count(), 3u);
    }
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    Fill(store, unread, {Page(1)}); // 次の起動からは、開かなくても複製する
    CHECK_EQ(store.Count(), 4u);
}

TEST(ClearingCanBeCancelled)
{
    const TempFolder temp;
    for (int i = 0; i < 10; ++i) WriteCopies(temp.Path(), "\\\\nas\\" + std::to_string(i), 300);
    size_t rest = 0;
    {
        CopyStore store(OptionsFor(temp.Path()), kIgnore);
        CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 3000; }));
        store.Clear();
        CHECK(WaitUntil([&] { return store.Count() < 2900; }));
        store.CancelClear();
        CHECK(WaitUntil([&] { return Cleared(store); }, 1000ms));
        rest = store.Count();
        CHECK(rest > 0 && rest == CountImages(temp.Path()) && store.Used().left == 0); // 使用中とは数えない
    }
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(store.Count() == rest && CountImages(temp.Path()) == rest); // 残りは、記録と一致していて使える
    store.Clear(); // 中止した後も、また消せる
    CHECK(WaitUntil([&] { return Cleared(store); }));
    CHECK(Files(temp.Path()).empty());
}

TEST(ClosingStopsClearing)
{
    const TempFolder temp;
    WriteCopies(temp.Path(), kNas, 3000);
    size_t rest = 0;
    {
        CopyStore store(OptionsFor(temp.Path()), kIgnore);
        CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 3000; }));
        store.Clear();
        CHECK(WaitUntil([&] { return store.Count() < 2990; }));
    }
    rest = CountImages(temp.Path());
    CHECK(rest > 0);
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(store.Count() == rest && !store.Used().clearing); // 続きは消さない
}

TEST(CopiesInUseAreClearedLater)
{
    const TempFolder temp;
    const Clock clock;
    CopyStore::Options options = OptionsFor(temp.Path(), clock);
    options.cleanupDelay = 0ms;
    options.cleanupInterval = 500ms;
    CopyStore store(options, kIgnore);
    Fill(store, kNas, {Page(1), Page(2), Page(3)});
    {
        const UniqueHandle lock = Hold(IndexFile(temp.Path()).parent_path() / L"2.img");
        CHECK(static_cast<bool>(lock));
        store.Clear();
        CHECK(WaitUntil([&] { return Cleared(store); }));
        CHECK(store.Used().left == 1 && store.Used().count == 1 && Has(store, kNas, Page(2)));
        store.Touch(kNas);
        Read(store, kNas, {Page(1)});
        CHECK(WaitUntil([&] { return Has(store, kNas, Page(1)); }));
    }
    CHECK(WaitUntil([&] { return !Has(store, kNas, Page(2)); })); // 期限の前でも消し直す
    CHECK(WaitUntil([&] { return store.Idle(); }));
    CHECK(Has(store, kNas, Page(1)) && CountImages(temp.Path()) == 1); // 作り直した複製は消さない
}

TEST(ClearingDoesNotFollowLinks)
{
    const TempFolder temp, other;
    CopyStore store(OptionsFor(temp.Path()), kIgnore);
    Fill(store, kNas, {Page(1), Page(2)});
    const fs::path folder = IndexFile(temp.Path()).parent_path(), moved = other.Path() / L"大切";
    fs::rename(folder, moved);
    const std::wstring command = L"cmd /c mklink /J \"" + folder.wstring() + L"\" \"" + moved.wstring() + L"\" >nul";
    CHECK(_wsystem(command.c_str()) == 0);
    store.Clear();
    CHECK(WaitUntil([&] { return Cleared(store); }));
    CHECK(store.Used().left == 2 && CountImages(moved) == 2);
    fs::remove(folder); // リンクだけを消す
    store.Clear(); // 外から消されていたら、使用量からも除く
    CHECK(WaitUntil([&] { return Cleared(store); }));
    CHECK(store.Used().left == 0 && store.Used().count == 0);
}

TEST(ClearingWorksWhileCopyingIsOff)
{
    const TempFolder temp;
    const fs::path before = temp.Path() / L"前", after = temp.Path() / L"後";
    CopyStore store(OptionsFor(before), kIgnore);
    Fill(store, kNas, {Page(1), Page(2)});
    CopyStore::Settings settings = SettingsFor(before);
    settings.enabled = false;
    store.Configure(settings);
    store.Clear();
    CHECK(WaitUntil([&] { return Cleared(store); }));
    CHECK(Files(before).empty());

    settings = SettingsFor(after); // 場所を変えたら、開き直さなくても複製する
    store.Configure(settings);
    CHECK(WaitUntil([&] { return store.Used().counted; }));
    Read(store, kNas, {Page(1)});
    CHECK(WaitUntil([&] { return store.Idle() && store.Count() == 1; }));
}
