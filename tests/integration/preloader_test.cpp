#include "platform/preloader.h"
#include "platform/win_error.h"
#include "sample_image.h"
#include "temp_folder.h"
#include "test.h"
#include "wait_until.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

using namespace iv;
using namespace iv::test;
using namespace std::chrono_literals;

namespace {

constexpr uint64_t kPlenty = 1ull << 30;
constexpr Size kArea{100, 100};           // 展開後は 40,000 バイト
constexpr uint64_t kDecoded = 40000, kFile = 1000;

struct Event {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Event() { CloseHandle(handle); }
    void Set() const { SetEvent(handle); }
    bool Wait(DWORD ms = 10000) const { return WaitForSingleObject(handle, ms) == WAIT_OBJECT_0; }
};

// ファイル名の番号を中身の先頭に入れる。展開は大きさだけを合わせる。
struct Log {
    std::mutex mutex;
    std::vector<int> decoded;
    void Add(int page) { const std::scoped_lock lock(mutex); decoded.push_back(page); }
    std::vector<int> Decoded() { const std::scoped_lock lock(mutex); return decoded; }
};

Preloader::Functions Fake(const std::shared_ptr<Log>& log = std::make_shared<Log>())
{
    Preloader::Functions f;
    f.read = [](const std::wstring& path, const std::stop_token&) {
        FileBytes bytes(kFile);
        bytes[0] = static_cast<uint8_t>(_wtoi(path.substr(path.rfind(L'\\') + 1).c_str()));
        return bytes;
    };
    f.measure = [](std::span<const uint8_t>) { return Size{400, 400}; };
    f.decode = [log](std::span<const uint8_t> file, Size target) {
        log->Add(file[0]);
        Image image;
        image.size = target;
        image.sourceSize = {400, 400};
        image.pixels = std::make_unique<uint8_t[]>(static_cast<size_t>(image.ByteCount()));
        return image;
    };
    return f;
}

PageList Pages(int count)
{
    std::vector<PageInfo> pages;
    for (int i = 0; i < count; ++i) pages.push_back({std::to_string(i) + ".jpg", kFile});
    return std::make_shared<const std::vector<PageInfo>>(std::move(pages));
}

std::vector<PlanItem> Items(std::initializer_list<size_t> pages, bool keepFile = false, bool reduced = false)
{
    std::vector<PlanItem> items;
    for (const size_t page : pages) items.push_back({0, page, true, keepFile, reduced});
    return items;
}

const auto kIgnore = [] {};

// フォルダーが1つの場合の書き方。
class Single : public Preloader {
public:
    using Preloader::Preloader;
    void SetFolder(std::wstring path, PageList pages, int readThreads) { Preloader::SetFolder(1, std::move(path), std::move(pages), readThreads); }
    void SetPlan(std::vector<PlanItem> items, Size area, uint64_t limit) { Preloader::SetPlan({std::move(items), true}, {1}, area, limit); }
    void Retry(size_t page) { Preloader::Retry({1, page}); }
    auto Find(size_t page) const { return Preloader::Find({1, page}); }
    auto FindFile(size_t page) const { return Preloader::FindFile({1, page}); }
    LoadError Error(size_t page) const { return Preloader::Error({1, page}); }
};

PlanItem Item(size_t folder, size_t page, bool keepFile = false) { return {folder, page, true, keepFile, false}; }

} // namespace

TEST(PreloadsInPlanOrder)
{
    const auto log = std::make_shared<Log>();
    Single p(kIgnore, Fake(log), 1);
    p.SetFolder(L"C:\\x", Pages(10), 1);
    p.SetPlan(Items({5, 6, 4, 7, 3}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(log->Decoded() == (std::vector<int>{5, 6, 4, 7, 3}));
    CHECK(p.Find(5) && p.Find(5)->size == kArea && !p.Find(8));
}

TEST(CurrentPageComesBeforeEverything)
{
    // 表示中のページを読み終えるまで、ほかの読み込みを始めない
    const auto started = std::make_shared<Event>(), release = std::make_shared<Event>();
    const auto reads = std::make_shared<std::atomic<int>>(0);
    auto f = Fake();
    f.read = [=, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        ++*reads;
        if (path.ends_with(L"\\3.jpg")) {
            started->Set();
            release->Wait();
        }
        return read(path, stop);
    };
    Single p(kIgnore, f, 4);
    p.SetFolder(L"C:\\x", Pages(10), 4);
    p.SetPlan(Items({3, 4, 2, 5}), kArea, kPlenty);
    CHECK(started->Wait());
    std::this_thread::sleep_for(50ms); // ほかが始まらないことを確かめる
    CHECK_EQ(reads->load(), 1);
    release->Set();
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK_EQ(reads->load(), 4);
}

// 約1MB の元ファイルをヒープに置くと、解放しても OS に戻らず、開閉を繰り返すたびに消費が増えた
TEST(ReleasedFileIsReturnedToSystem)
{
    for (const size_t size : {size_t{300} << 10, size_t{900} << 10, size_t{5} << 20}) {
        auto file = std::make_unique<FileBytes>(size);
        const void* data = file->data();
        MEMORY_BASIC_INFORMATION info{};
        CHECK(VirtualQuery(data, &info, sizeof info) && info.State == MEM_COMMIT);
        file.reset();
        CHECK(VirtualQuery(data, &info, sizeof info) && info.State == MEM_FREE);
    }
}

// メモリが枯渇すると、例外を処理するためのスタックも広げられず、捕まえる前に異常終了した
TEST(ThreadStackIsCommittedUpFront)
{
    size_t committed = 0;
    std::thread([&committed] {
        char here = 0;
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(&here, &info, sizeof info)) return;
        // 予約した範囲の下端から、使える状態の領域が始まる所を探す
        const char* page = static_cast<const char*>(info.AllocationBase);
        while (page < &here && VirtualQuery(page, &info, sizeof info) && (info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD)))
            page = static_cast<const char*>(info.BaseAddress) + info.RegionSize;
        committed = static_cast<size_t>(&here - page);
    }).join();
    CHECK(committed >= 128 * 1024);
}

TEST(NewPlanReleasesOldPages)
{
    Single p(kIgnore, Fake(), 4);
    p.SetFolder(L"C:\\x", Pages(10), 4);
    p.SetPlan(Items({0, 1, 2, 3}, true), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK_EQ(p.UsedBytes(), 4 * (kDecoded + kFile));
    p.SetPlan(Items({3, 4}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle() && p.UsedBytes() == 2 * kDecoded; }));
    CHECK(!p.Find(0) && p.Find(3) && p.Find(4));
    p.Clear();
    CHECK(WaitUntil([&] { return p.UsedBytes() == 0; }));
}

TEST(UsageNeverExceedsLimit)
{
    constexpr uint64_t kLimit = 5 * kDecoded;
    Single p(kIgnore, Fake(), 8);
    p.SetFolder(L"C:\\x", Pages(40), 8);
    for (size_t first = 0; first + 4 <= 40; ++first) {
        p.SetPlan(Items({first, first + 1, first + 2, first + 3}), kArea, kLimit);
        CHECK(WaitUntil([&] { return p.Find(first) != nullptr; }));
    }
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.PeakBytes() <= kLimit + kDecoded + kFile); // 表示中の1枚だけは例外
    p.SetExternalBytes(kLimit);
    p.SetPlan(Items({0, 1, 2}), kArea, kLimit);
    CHECK(WaitUntil([&] { return p.Find(0) != nullptr; })); // 上限を超えていても、表示中は読む
    std::this_thread::sleep_for(50ms);
    CHECK(!p.Find(1));
    p.SetExternalBytes(0);
    CHECK(WaitUntil([&] { return p.Find(1) && p.Find(2); }));
}

TEST(ReadAheadLeavesRoomForDecoding)
{
    // 元ファイルを先に読みすぎると、展開する枠がなくなって止まる
    constexpr uint64_t kBigFile = 60000;
    auto f = Fake();
    f.read = [](const std::wstring&, const std::stop_token&) { return FileBytes(kBigFile); };
    std::vector<PageInfo> pages;
    for (int i = 0; i < 4; ++i) pages.push_back({std::to_string(i) + ".jpg", kBigFile});
    constexpr uint64_t kLimit = 4 * kDecoded + kBigFile + 10000;
    Single p(kIgnore, f, 1);
    p.SetFolder(L"C:\\x", std::make_shared<const std::vector<PageInfo>>(std::move(pages)), 4);
    p.SetPlan(Items({0, 1, 2, 3}), kArea, kLimit);
    CHECK(WaitUntil([&] { return p.Idle(); }, 3s));
    CHECK(p.PeakBytes() <= kLimit);
}

TEST(ReplacedImageIsReleased)
{
    // 試作の不具合: 差し替えた古い画像が、次の操作まで残った
    Single p(kIgnore, Fake(), 2);
    p.SetFolder(L"C:\\x", Pages(3), 2);
    p.SetPlan(Items({0, 1, 2}, true, true), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.Find(1)->size == (Size{50, 50}));
    p.SetPlan(Items({0, 1, 2}, true), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle() && p.UsedBytes() == 3 * (kDecoded + kFile); }));
    CHECK(p.Find(1)->size == kArea);
}

TEST(OldSizeIsShownUntilReplaced)
{
    const auto release = std::make_shared<Event>();
    auto f = Fake();
    f.decode = [release, decode = f.decode](std::span<const uint8_t> file, Size target) {
        if (target == Size(200, 200)) release->Wait();
        return decode(file, target);
    };
    Single p(kIgnore, f, 2);
    p.SetFolder(L"C:\\x", Pages(3), 2);
    p.SetPlan(Items({0, 1}, true), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    p.SetPlan(Items({0, 1}, true), {200, 200}, kPlenty);
    CHECK(p.Find(0) && p.Find(0)->size == kArea);
    release->Set();
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.Find(0)->size == (Size{200, 200}) && p.Find(1)->size == (Size{200, 200}));
}

TEST(CurrentPageKeepsFullQuality)
{
    Single p(kIgnore, Fake(), 2);
    p.SetFolder(L"C:\\x", Pages(3), 2);
    p.SetPlan(Items({0, 1}, true), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    p.SetPlan(Items({0, 1}, true, true), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.Find(0)->size == kArea && p.Find(1)->size == (Size{50, 50}));
}

TEST(AllocationFailureWaitsForNewPlan)
{
    // 試作の不具合: 確保の失敗を1万回以上繰り返した
    const auto fail = std::make_shared<std::atomic<bool>>(true);
    const auto attempts = std::make_shared<std::atomic<int>>(0);
    auto f = Fake();
    f.decode = [=, decode = f.decode](std::span<const uint8_t> file, Size target) {
        if (*fail) {
            ++*attempts;
            throw std::bad_alloc();
        }
        return decode(file, target);
    };
    Single p(kIgnore, f, 4);
    p.SetFolder(L"C:\\x", Pages(5), 4);
    p.SetPlan(Items({0, 1, 2}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return *attempts > 0; }));
    std::this_thread::sleep_for(50ms); // 繰り返さないことを確かめる
    CHECK_EQ(attempts->load(), 1);
    const auto events = p.TakeEvents();
    CHECK(std::ranges::any_of(events, [](const auto& e) { return e.kind == Preloader::Event::Kind::OutOfMemory; }));

    for (int i = 0; i < 10; ++i) { // 続けて失敗したら、理由を示してあきらめる
        p.SetPlan(Items({0}), kArea, kPlenty / 2);
        // 失敗の処理が済んでから、次の計画を渡す
        CHECK(WaitUntil([&] {
            return p.Error(0) != LoadError::None ||
                   std::ranges::any_of(p.TakeEvents(), [](const auto& e) { return e.kind == Preloader::Event::Kind::OutOfMemory; });
        }));
    }
    CHECK(WaitUntil([&] { return p.Error(0) == LoadError::OutOfMemory; }));
    *fail = false;
    p.SetPlan(Items({0, 1, 2}), kArea, kPlenty); // 上限が戻ったら、もう一度試す
    CHECK(WaitUntil([&] { return p.Find(0) && p.Find(1) && p.Find(2); }));
}

TEST(BrokenPageDoesNotStopPreloading)
{
    auto f = Fake();
    const auto broken = std::make_shared<std::atomic<bool>>(true);
    f.measure = [=, measure = f.measure](std::span<const uint8_t> file) {
        if (file[0] == 0 && *broken) throw LoadFailure(LoadError::BadImage, "test");
        if (file[0] == 1 && *broken) throw 1;
        return measure(file);
    };
    Single p(kIgnore, f, 2);
    p.SetFolder(L"C:\\x", Pages(4), 2);
    p.SetPlan(Items({0, 1, 2, 3}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.Error(0) == LoadError::BadImage && p.Error(1) == LoadError::ReadFailed && p.Find(2) && p.Find(3));
    *broken = false;
    p.Retry(0);
    CHECK(WaitUntil([&] { return p.Find(0) != nullptr; }));
}

TEST(StuckReadDoesNotBlockNextFolder)
{
    const auto started = std::make_shared<Event>(), release = std::make_shared<Event>();
    auto f = Fake();
    f.read = [=, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        if (path.starts_with(L"C:\\stuck")) {
            started->Set();
            release->Wait();
        }
        return read(path, stop);
    };
    auto p = std::make_unique<Single>(kIgnore, f, 2);
    p->SetFolder(L"C:\\stuck", Pages(3), 2);
    p->SetPlan(Items({0, 1}), kArea, kPlenty);
    CHECK(started->Wait());
    p->SetFolder(L"C:\\x", Pages(3), 2);
    p->SetPlan(Items({0, 1}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p->Find(0) && p->Find(1); }));
    p->SetFolder(L"C:\\stuck", Pages(3), 2);
    p->SetPlan(Items({0}), kArea, kPlenty);
    const auto begin = std::chrono::steady_clock::now();
    p.reset();
    CHECK(std::chrono::steady_clock::now() - begin < 1s);
    release->Set();
    std::this_thread::sleep_for(50ms); // 切り離したスレッドが、安全に終わる
}

TEST(PreloadsRealFiles)
{
    const TempFolder folder;
    folder.Write(L"0.jpg", MakeJpeg(640, 320, 6));
    folder.Write(L"1.jpg", std::vector<uint8_t>(10));
    const auto notified = std::make_shared<std::atomic<int>>(0);
    Single p([notified] { ++*notified; });
    p.SetFolder(folder.Path().wstring(), Pages(3), 4);
    p.SetPlan(Items({0, 1, 2}, true), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.Find(0) && p.Find(0)->size == (Size{50, 100}) && p.Find(0)->sourceSize == (Size{320, 640}));
    CHECK(p.FindFile(0) && p.FindFile(0)->size() > 100);
    CHECK(p.Error(1) == LoadError::BadImage && p.Error(2) == LoadError::NotFound);
    CHECK_EQ(notified->load(), 1); // 受け取るまで、繰り返し通知しない
    const auto events = p.TakeEvents();
    CHECK(std::ranges::any_of(events, [](const auto& e) { return e.kind == Preloader::Event::Kind::Measured && e.size == Size(320, 640); }));
}

TEST(RapidPlanChangesAreSafe)
{
    Single p(kIgnore, Fake(), 8);
    for (int folder = 0; folder < 20; ++folder) {
        p.SetFolder(L"C:\\x", Pages(60), 8);
        for (size_t i = 0; i < 50; ++i) {
            p.SetPlan(Items({i, i + 1, i + 2, i + 5}, i % 3 == 0, i % 5 == 0), i % 7 ? kArea : Size{60, 60}, 6 * kDecoded);
            p.TakeEvents();
            p.Find(i);
        }
    }
    CHECK(WaitUntil([&] { return p.Idle(); }));
    p.Clear();
    CHECK(WaitUntil([&] { return p.UsedBytes() == 0; }));
}

TEST(MovingBetweenFoldersKeepsImages)
{
    const auto log = std::make_shared<Log>();
    Preloader p(kIgnore, Fake(log), 1);
    p.SetFolder(10, L"C:\\a", Pages(4), 1);
    p.SetFolder(20, L"C:\\b", Pages(4), 1);
    p.SetPlan({{Item(0, 0), Item(0, 1), Item(1, 3)}, true}, {10, 20}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    // 並べ替えた後の計画。番号が同じなら、同じフォルダーとして扱う
    p.SetPlan({{Item(0, 3), Item(0, 2), Item(1, 0)}, true}, {20, 10}, kArea, kPlenty);
    CHECK(p.Find({20, 3}) && p.Find({10, 0}));
    CHECK(WaitUntil([&] { return p.Idle() && p.UsedBytes() == 3 * kDecoded; }));
    CHECK(log->Decoded() == (std::vector<int>{0, 1, 3, 2}));
    const auto events = p.TakeEvents();
    CHECK(std::ranges::any_of(events, [](const auto& e) { return e.kind == Preloader::Event::Kind::Decoded && e.key == PageKey{20, 3}; }));
}

TEST(UnresponsiveLocationDoesNotBlockOthers)
{
    const auto started = std::make_shared<Event>(), release = std::make_shared<Event>();
    auto f = Fake();
    f.read = [=, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        if (path.starts_with(L"\\\\nas")) {
            started->Set();
            release->Wait();
        }
        return read(path, stop);
    };
    Preloader p(kIgnore, f, 2);
    p.SetFolder(1, L"\\\\nas\\share\\a", Pages(9), 4);
    p.SetFolder(2, L"C:\\x", Pages(9), 2);
    // 一覧モード: 応答しない場所が先に並んでいても、ほかは表示できる
    p.SetPlan({{Item(0, 0), Item(0, 1), Item(0, 2), Item(0, 3), Item(0, 4), Item(1, 0), Item(1, 1)}}, {1, 2}, kArea, kPlenty);
    CHECK(started->Wait());
    CHECK(WaitUntil([&] { return p.Find({2, 0}) && p.Find({2, 1}); }));
    // 応答しないページを表示中でも、ほかの場所のファイルは読んでおく
    p.SetPlan({{Item(0, 0), Item(1, 2, true)}, true}, {1, 2}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.FindFile({2, 2}) != nullptr; }));
    release->Set();
}

TEST(RemovedFolderGivesUpItsReaders)
{
    // 応答しないフォルダーを外したら、同じ接続先のほかのフォルダーを読めるようにする
    const auto stuck = std::make_shared<std::atomic<int>>(0);
    const auto release = std::make_shared<Event>();
    auto f = Fake();
    f.read = [=, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        if (path.starts_with(L"\\\\nas\\share\\stuck")) {
            ++*stuck;
            release->Wait();
        }
        return read(path, stop);
    };
    Preloader p(kIgnore, f, 2);
    p.SetFolder(1, L"\\\\nas\\share\\stuck", Pages(4), 2);
    p.SetFolder(2, L"\\\\NAS\\other", Pages(4), 2);
    p.SetPlan({{Item(0, 0), Item(0, 1), Item(1, 0)}}, {1, 2}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return *stuck == 2; }));
    p.RemoveFolder(1);
    p.SetPlan({{Item(0, 0)}, true}, {2}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Find({2, 0}) != nullptr; }));
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(!p.Find({1, 0}) && p.Error({1, 0}) == LoadError::None);
    release->Set();
    CHECK(WaitUntil([&] { return p.UsedBytes() == kDecoded; })); // 遅れて届いた分は捨てる
}

TEST(RemovingManyFoldersKeepsTheRest)
{
    // 応答しないものと、読み終えたものをまとめて外す。残したフォルダーは、同じ接続先でも読める
    const auto stuck = std::make_shared<std::atomic<int>>(0);
    const auto release = std::make_shared<Event>();
    auto f = Fake();
    f.read = [=, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        if (path.starts_with(L"\\\\nas\\stuck")) {
            ++*stuck;
            release->Wait();
        }
        return read(path, stop);
    };
    Preloader p(kIgnore, f, 2);
    p.SetFolder(1, L"\\\\nas\\stuck1", Pages(4), 2);
    p.SetFolder(2, L"\\\\nas\\stuck2", Pages(4), 2);
    p.SetFolder(3, L"\\\\nas\\kept", Pages(4), 2);
    p.SetFolder(4, L"C:\\read", Pages(4), 1);
    p.SetPlan({{Item(3, 0), Item(0, 0), Item(1, 0), Item(2, 0)}}, {1, 2, 3, 4}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return *stuck == 2 && p.Find({4, 0}); }));
    CHECK(!p.Find({3, 0}));
    p.RemoveFolders(std::vector<uint64_t>{1, 2, 4, 99}); // 99 は登録していない
    CHECK(WaitUntil([&] { return p.Find({3, 0}) != nullptr; })); // 計画を渡し直さなくても、残りを続ける
    CHECK(!p.Find({1, 0}) && !p.Find({4, 0}));
    release->Set();
    CHECK(WaitUntil([&] { return p.Idle() && p.UsedBytes() == kDecoded; }));
    // 接続先ごと外した場所も、登録し直せば読める
    p.SetFolder(4, L"C:\\read", Pages(4), 1);
    p.SetPlan({{Item(1, 1)}}, {3, 4}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Find({4, 1}) != nullptr; }));
    p.RemoveFolders(std::vector<uint64_t>{3, 4});
    CHECK(WaitUntil([&] { return p.UsedBytes() == 0; }));
}

TEST(ReadSlotsArePerLocation)
{
    struct Counter {
        std::atomic<int> now = 0, peak = 0;
    };
    const auto nas = std::make_shared<Counter>(), local = std::make_shared<Counter>();
    auto f = Fake();
    f.read = [=, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        Counter& counter = path.starts_with(L"C:") ? *local : *nas;
        const int now = ++counter.now;
        for (int peak = counter.peak; now > peak && !counter.peak.compare_exchange_weak(peak, now);) {}
        std::this_thread::sleep_for(2ms); // 同時に読む状態を作る
        --counter.now;
        return read(path, stop);
    };
    Preloader p(kIgnore, f, 2);
    p.SetFolder(1, L"\\\\nas\\a", Pages(20), 2);
    p.SetFolder(2, L"\\\\nas\\b", Pages(20), 2);
    p.SetFolder(3, L"C:\\c", Pages(20), 3);
    std::vector<PlanItem> items;
    for (size_t page = 0; page < 20; ++page)
        for (size_t folder = 0; folder < 3; ++folder) items.push_back(Item(folder, page));
    p.SetPlan({items}, {1, 2, 3}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK_EQ(nas->peak.load(), 2);
    CHECK(local->peak >= 2 && local->peak <= 3);
}

TEST(LimitIsSharedByFolders)
{
    constexpr uint64_t kLimit = 6 * kDecoded;
    Preloader p(kIgnore, Fake(), 8);
    std::vector<uint64_t> ids;
    for (uint64_t id = 1; id <= 30; ++id) {
        p.SetFolder(id, id % 2 ? L"C:\\x" : L"\\\\nas\\x", Pages(10), 4);
        ids.push_back(id);
    }
    for (size_t here = 0; here + 2 < 30; ++here) {
        p.SetPlan({{Item(here, 0), Item(here, 1), Item(here + 1, 0), Item(here + 2, 0)}, true}, ids, kArea, kLimit);
        CHECK(WaitUntil([&] { return p.Find({ids[here], 0}) != nullptr; }));
    }
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.PeakBytes() <= kLimit + kDecoded + kFile);
    p.Clear();
    CHECK(WaitUntil([&] { return p.UsedBytes() == 0 && p.Idle(); }));
}

// 解放に時間がかかっている間に次々とページを変えると、上限の例外が何枚分も重なっていた
TEST(CurrentPagesDoNotPileUpOverLimit)
{
    constexpr Size kLarge{5600, 5600};
    constexpr uint64_t kBytes = 5600ull * 5600 * 4;
    auto f = Fake();
    f.measure = [](std::span<const uint8_t>) { return Size{5600, 5600}; };
    f.decode = [](std::span<const uint8_t> file, Size target) {
        Image image;
        image.size = image.sourceSize = target;
        image.pixels = std::make_unique_for_overwrite<uint8_t[]>(static_cast<size_t>(image.ByteCount()));
        if (file[0] == 0) std::fill_n(image.pixels.get(), image.ByteCount(), uint8_t{1}); // 最初の1枚だけ、解放に時間がかかる
        return image;
    };
    Single p(kIgnore, f, 2);
    p.SetFolder(L"C:\\x", Pages(10), 1);
    for (size_t page = 0; page < 10; ++page) {
        p.SetPlan(Items({page}), kLarge, kBytes);
        CHECK(WaitUntil([&] { return p.Find(page) != nullptr; }));
    }
    CHECK(p.PeakBytes() <= 2 * kBytes + kFile);
}

TEST(RapidFolderChangesAreSafe)
{
    Preloader p(kIgnore, Fake(), 8);
    for (uint64_t i = 0; i < 300; ++i) {
        const uint64_t id = i % 5 + 1;
        p.SetFolder(id, i % 2 ? L"C:\\x" : L"D:\\x", Pages(20), 4);
        p.SetPlan({{Item(0, i % 20), Item(1, 3), Item(2, 4), Item(9, 1), Item(1, 99)}, i % 3 == 0}, {id, id % 5 + 1, 77}, kArea, 6 * kDecoded);
        if (i % 4 == 0) p.RemoveFolder(id % 5 + 1);
        p.TakeEvents();
        p.Find({id, i % 20});
    }
    CHECK(WaitUntil([&] { return p.Idle(); }));
    p.Clear();
    CHECK(WaitUntil([&] { return p.UsedBytes() == 0; }));
}

TEST(ConnectionNames)
{
    CHECK_EQ(ConnectionName(L"\\\\NAS\\a\\b"), std::wstring(L"\\\\nas"));
    CHECK_EQ(ConnectionName(L"\\\\?\\UNC\\Nas\\a"), std::wstring(L"\\\\nas"));
    CHECK_EQ(ConnectionName(L"c:\\a"), std::wstring(L"c:"));
    CHECK_EQ(ConnectionName(L"\\\\?\\C:\\a"), std::wstring(L"c:"));
}
TEST(ChangedFolderKeepsUnchangedPages)
{
    const auto log = std::make_shared<Log>();
    Preloader p(kIgnore, Fake(log), 2);
    p.SetFolder(1, L"C:\\x", Pages(4), 2);
    p.SetPlan({{Item(0, 0, true), Item(0, 1, true), Item(0, 2, true)}, true}, {1}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    const auto first = p.Find({1, 0});
    log->decoded.clear();
    // 0 はそのまま、1 は更新、2 は末尾へ移った
    p.SetFolder(1, L"C:\\x", Pages(3), 2, {0, SIZE_MAX, 2});
    CHECK(p.Find({1, 0}) == first && !p.Find({1, 1}) && p.Find({1, 2})); // 計画を渡す前から表示できる
    p.SetPlan({{Item(0, 0), Item(0, 1)}, true}, {1}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle() && p.UsedBytes() == 2 * kDecoded; })); // 計画にない引き継ぎ分は手放す
    CHECK(log->Decoded() == std::vector<int>{1} && p.Find({1, 0}) == first && !p.Find({1, 2}));
}

TEST(DeadConnectionIsNotReadRepeatedly)
{
    // 切断中に全部のページを試すと、1件ごとに長い待ちが起きる
    const auto dead = std::make_shared<std::atomic<bool>>(true);
    const auto reads = std::make_shared<std::atomic<int>>(0);
    auto f = Fake();
    f.read = [=, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        if (path.starts_with(L"\\\\nas")) {
            ++*reads;
            if (*dead) throw LoadFailure(LoadError::Unreachable, "test");
        }
        return read(path, stop);
    };
    Preloader p(kIgnore, f, 2);
    p.SetFolder(1, L"\\\\nas\\a", Pages(50), 2);
    p.SetFolder(2, L"C:\\x", Pages(3), 2);
    const auto plan = [&](size_t current) {
        Plan plan{{Item(0, current)}, true};
        for (size_t i = 0; i < 50; ++i) if (i != current) plan.items.push_back(Item(0, i));
        plan.items.push_back(Item(1, 0));
        p.SetPlan(plan, {1, 2}, kArea, kPlenty);
    };
    plan(0);
    CHECK(WaitUntil([&] { return p.Idle() && p.Find({2, 0}); })); // ほかの接続先は続ける
    CHECK(p.Error({1, 0}) == LoadError::Unreachable && *reads <= 4);
    plan(7); // 表示しようとしたページは試す
    CHECK(WaitUntil([&] { return p.Error({1, 7}) == LoadError::Unreachable; }));
    *dead = false;
    p.Retry({1, 7});
    CHECK(WaitUntil([&] { return p.Idle() && p.Find({1, 7}) && p.Find({1, 40}); })); // 読めたら、残りも再開する
    CHECK(p.Error({1, 0}) == LoadError::Unreachable);
    p.RetryFolder(1);
    CHECK(WaitUntil([&] { return p.Find({1, 0}) != nullptr; }));
}

TEST(AuthenticationFailureIsNotRepeated)
{
    const auto reads = std::make_shared<std::atomic<int>>(0);
    auto f = Fake();
    f.read = [=](const std::wstring&, const std::stop_token&) -> FileBytes {
        ++*reads;
        throw LoadFailure(LoadError::Authentication, "test");
    };
    Single p(kIgnore, f, 1);
    p.SetFolder(L"\\\\nas\\a", Pages(5), 1);
    for (size_t page = 0; page < 5; ++page) {
        p.SetPlan(Items({page}), kArea, kPlenty);
        p.Retry(page);
        CHECK(WaitUntil([&] { return p.Error(page) == LoadError::Authentication; }));
    }
    CHECK_EQ(reads->load(), 1); // めくるたびに試すと、アカウントがロックされる
    p.RetryFolder(1);
    CHECK(WaitUntil([&] { return *reads == 2; }));
}

TEST(InterruptedPageGivesUpStuckRead)
{
    const auto started = std::make_shared<Event>(), release = std::make_shared<Event>();
    const auto stuck = std::make_shared<std::atomic<bool>>(true);
    auto f = Fake();
    f.read = [=, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        if (stuck->exchange(false)) {
            started->Set();
            release->Wait();
            throw LoadFailure(LoadError::ReadFailed, "late");
        }
        return read(path, stop);
    };
    Single p(kIgnore, f, 1);
    p.SetFolder(L"\\\\nas\\a", Pages(3), 1);
    p.SetPlan(Items({0, 1}), kArea, kPlenty);
    CHECK(started->Wait());
    p.Interrupt({1, 0});
    CHECK(p.Error(0) == LoadError::Cancelled);
    p.SetPlan(Items({0, 1}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Find(1) != nullptr; })); // 応答を待っているスレッドの代わりが読む
    p.Retry(0);
    CHECK(WaitUntil([&] { return p.Find(0) != nullptr; }));
    release->Set();
    std::this_thread::sleep_for(50ms);
    CHECK(p.Find(0) && p.Error(0) == LoadError::None); // 遅れて届いた結果は捨てる
}

namespace {

// 保存場所の代わりと、手元の複製の代わり
struct Copies {
    std::atomic<bool> present = true, broken = false, undecodable = false;
    std::atomic<int> bad = 0, reads = 0, loaded = 0;
    std::atomic<bool> sourceFails = false;
    Size original; // 縮小版なら、元の大きさ
};

Preloader::Functions WithCopies(const std::shared_ptr<Copies>& copies, Preloader::Functions f)
{
    f.copies = [copies](const std::wstring&) { return [copies](const PageInfo&) { return copies->present.load(); }; };
    f.readCopy = [copies](const std::wstring&, const PageInfo&, const std::stop_token&) {
        ++copies->reads;
        if (copies->broken) throw LoadFailure(LoadError::ReadFailed, "test");
        FileBytes bytes(copies->original.width ? 10 : kFile);
        bytes[0] = copies->undecodable ? 99 : 1;
        return Preloader::Copy{std::move(bytes), copies->original};
    };
    f.badCopy = [copies](const std::wstring&, const PageInfo&) { ++copies->bad; copies->present = false; };
    f.loaded = [copies](const std::wstring&, const PageInfo&, std::shared_ptr<const FileBytes>) { ++copies->loaded; };
    f.read = [copies, read = f.read](const std::wstring& path, const std::stop_token& stop) {
        if (copies->sourceFails) throw LoadFailure(LoadError::Unreachable, "test");
        return read(path, stop);
    };
    // 縮小版は 50x50、元は 400x400
    f.measure = [](std::span<const uint8_t> file) { return file.size() == 10 ? Size{50, 50} : Size{400, 400}; };
    f.decode = [decode = f.decode](std::span<const uint8_t> file, Size target) {
        if (file[0] == 99) throw LoadFailure(LoadError::BadImage, "test");
        return decode(file, target);
    };
    return f;
}

} // namespace

TEST(CopiesDoNotWaitForStuckLocation)
{
    const auto copies = std::make_shared<Copies>();
    const auto release = std::make_shared<Event>();
    auto f = Fake();
    f.read = [release](const std::wstring&, const std::stop_token&) -> FileBytes { release->Wait(); throw LoadFailure(LoadError::Unreachable, "test"); };
    f = WithCopies(copies, f);
    f.copies = [](const std::wstring&) { return [](const PageInfo& page) { return page.name != "0.jpg"; }; }; // 0 だけは複製がない
    Single p(kIgnore, f, 2);
    p.SetFolder(L"\\\\nas\\x", Pages(10), 1);
    p.SetPlan(Items({0, 1, 2, 3}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Find(1) && p.Find(2) && p.Find(3); }));
    CHECK(!p.Find(0) && copies->reads == 3);
    release->Set();
    CHECK(WaitUntil([&] { return p.Error(0) == LoadError::Unreachable && p.Idle(); }));
    p.SetPlan(Items({4, 5}), kArea, kPlenty); // 接続先が使えなくても、複製は読む
    CHECK(WaitUntil([&] { return p.Find(4) && p.Find(5); }));
}

TEST(BrokenCopyFallsBackToLocation)
{
    for (const bool undecodable : {false, true}) {
        const auto copies = std::make_shared<Copies>();
        (undecodable ? copies->undecodable : copies->broken) = true;
        Single p(kIgnore, WithCopies(copies, Fake()), 1);
        p.SetFolder(L"\\\\nas\\x", Pages(3), 1);
        p.SetPlan(Items({1}), kArea, kPlenty);
        CHECK(WaitUntil([&] { return p.Find(1) != nullptr; }));
        CHECK(WaitUntil([&] { return p.Idle() && copies->loaded == 1; }));
        CHECK(p.Error(1) == LoadError::None && copies->bad == 1);
    }
}

TEST(PagesReadAgainUseNewCopies)
{
    const auto copies = std::make_shared<Copies>();
    copies->present = false;
    Single p(kIgnore, WithCopies(copies, Fake()), 1);
    p.SetFolder(L"\\\\nas\\x", Pages(5), 1);
    p.SetPlan(Items({0}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle() && copies->loaded == 1; }));
    copies->present = true; // 複製できた
    p.SetPlan(Items({1}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle() && !p.Find(0); }));
    copies->sourceFails = true;
    p.SetPlan(Items({0}), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Find(0) != nullptr; }));
    CHECK_EQ(copies->loaded.load(), 1);
}

TEST(ShrunkCopyIsReplacedByOriginal)
{
    const auto copies = std::make_shared<Copies>();
    copies->original = {400, 400};
    copies->sourceFails = true;
    Single p(kIgnore, WithCopies(copies, Fake()), 1);
    p.SetFolder(L"\\\\nas\\x", Pages(3), 1);
    p.SetPlan(Items({1}, true), kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Error(1) == LoadError::Unreachable; }));
    CHECK(p.Find(1) && p.Find(1)->size == Size(50, 50) && p.Find(1)->sourceSize == Size(400, 400)); // 元を読めなくても、縮小版を表示し続ける
    CHECK(!p.FindFile(1));
    copies->sourceFails = false;
    p.Retry(1);
    CHECK(WaitUntil([&] { return p.Find(1) && p.Find(1)->size == kArea && p.Idle(); }));
    CHECK(p.FindFile(1) && p.FindFile(1)->size() == kFile);
    // 縮小版で足りる大きさなら、保存場所からは読まない
    const int loaded = copies->loaded;
    p.SetPlan(Items({2}), {40, 40}, kPlenty);
    CHECK(WaitUntil([&] { return p.Find(2) && p.Idle(); }));
    CHECK(p.Find(2)->size == Size(40, 40) && copies->loaded == loaded);
}
