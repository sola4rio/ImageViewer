#include "platform/handles.h"
#include "platform/page_loader.h"
#include "sample_image.h"
#include "temp_folder.h"
#include "test.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace iv;
using namespace iv::test;
using namespace std::chrono_literals;

namespace {

// 自動リセットではないイベント。切り離したスレッドからも使えるよう、共有して持つ。
struct Event {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Event() { CloseHandle(handle); }
    void Set() const { SetEvent(handle); }
    bool Wait(DWORD ms = 10000) const { return WaitForSingleObject(handle, ms) == WAIT_OBJECT_0; }
};

struct Signal {
    HANDLE handle = CreateSemaphoreW(nullptr, 0, 1000, nullptr);
    ~Signal() { CloseHandle(handle); }
    std::function<void()> Notify() const { return [h = handle] { ReleaseSemaphore(h, 1, nullptr); }; }
    bool Wait(DWORD ms = 10000) const { return WaitForSingleObject(handle, ms) == WAIT_OBJECT_0; }
};

Image Tiny()
{
    Image image;
    image.size = image.sourceSize = {1, 1};
    image.pixels = std::make_unique<uint8_t[]>(4);
    return image;
}

} // namespace

TEST(LoaderDeliversInPriorityOrder)
{
    const Signal signal;
    PageLoader loader(signal.Notify(), [](const std::wstring&, Size, const std::stop_token&) { return Tiny(); });
    loader.RequestPages({{3, L"a", {}}, {1, L"b", {}}, {2, L"c", {}}});
    std::vector<uint64_t> ids;
    while (ids.size() < 3 && signal.Wait())
        for (const auto& page : loader.TakePages()) ids.push_back(page.id);
    CHECK(ids == (std::vector<uint64_t>{3, 1, 2}));
}

TEST(LoaderDropsSupersededRequests)
{
    const Signal signal;
    const auto started = std::make_shared<Event>(), release = std::make_shared<Event>();
    PageLoader loader(signal.Notify(), [=](const std::wstring& path, Size, const std::stop_token&) {
        if (path == L"old") {
            started->Set();
            release->Wait();
        }
        return Tiny();
    });
    loader.RequestPages({{1, L"old", {}}, {2, L"never", {}}});
    CHECK(started->Wait());
    loader.RequestPages({{3, L"new", {}}}); // 前の要求が止まっていても進む
    CHECK(signal.Wait());
    release->Set();
    CHECK(!signal.Wait(200)); // 古い要求の結果は届かない
    const auto pages = loader.TakePages();
    CHECK(pages.size() == 1 && pages[0].id == 3);
}

TEST(LoaderExitsWithinOneSecondWhenStuck)
{
    const auto started = std::make_shared<Event>(), release = std::make_shared<Event>(), left = std::make_shared<Event>();
    const auto called = std::make_shared<std::atomic<bool>>(false);
    auto loader = std::make_unique<PageLoader>([called] { *called = true; }, [=](const std::wstring&, Size, const std::stop_token&) {
        started->Set();
        release->Wait();
        left->Set();
        return Tiny();
    });
    loader->RequestPages({{1, L"stuck", {}}});
    CHECK(started->Wait());
    const auto begin = std::chrono::steady_clock::now();
    loader.reset();
    CHECK(std::chrono::steady_clock::now() - begin < 1s);
    release->Set();
    CHECK(left->Wait());
    std::this_thread::yield();
    CHECK(!*called); // 破棄した後は通知しない
}

TEST(LoaderReportsExceptions)
{
    const Signal signal;
    PageLoader loader(signal.Notify(), [](const std::wstring& path, Size, const std::stop_token&) -> Image {
        if (path == L"memory") throw std::bad_alloc();
        if (path == L"other") throw std::runtime_error("unexpected");
        throw 1;
    });
    loader.RequestPages({{1, L"memory", {}}, {2, L"other", {}}, {3, L"int", {}}});
    std::vector<LoadError> errors;
    while (errors.size() < 3 && signal.Wait())
        for (const auto& page : loader.TakePages()) errors.push_back(page.error);
    CHECK(errors == (std::vector{LoadError::OutOfMemory, LoadError::ReadFailed, LoadError::ReadFailed}));
}

TEST(LoaderReadsRealFolder)
{
    const TempFolder folder;
    folder.Write(L"2.jpg", MakeJpeg(64, 32, 6));
    folder.Write(L"1.jpg", std::vector<uint8_t>(10));
    const Signal signal;
    PageLoader loader(signal.Notify());
    loader.OpenFolder(7, folder.Path().wstring());
    CHECK(signal.Wait());
    const auto folders = loader.TakeFolders();
    CHECK(folders.size() == 1 && folders[0].id == 7 && folders[0].error == LoadError::None);
    CHECK(!folders.empty() && folders[0].pages && folders[0].pages->size() == 2);
    CHECK((*folders[0].pages)[0].name == "1.jpg" && (*folders[0].pages)[1].name == "2.jpg");
    CHECK(folders[0].readConcurrency >= 2);

    loader.RequestPages({{8, folder.Path().wstring() + L"\\1.jpg", {100, 100}}, {9, folder.Path().wstring() + L"\\2.jpg", {100, 100}}});
    std::vector<LoadedPage> pages;
    while (pages.size() < 2 && signal.Wait())
        for (auto& page : loader.TakePages()) pages.push_back(std::move(page));
    CHECK(pages.size() == 2 && pages[0].error == LoadError::BadImage && pages[1].error == LoadError::None);
    CHECK(pages.size() == 2 && pages[1].image.size == (Size{32, 64}));

    loader.OpenFolder(10, folder.Path().wstring() + L"\\none");
    CHECK(signal.Wait());
    const auto missing = loader.TakeFolders();
    CHECK(missing.size() == 1 && missing[0].id == 10 && missing[0].error == LoadError::NotFound);
}

TEST(BlockedReadIsCancelled)
{
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    CHECK(CreatePipe(&readEnd, &writeEnd, nullptr, 0));
    const UniqueHandle reader(readEnd), writer(writeEnd);
    const Event started, finished;
    DWORD error = ERROR_SUCCESS;
    std::stop_source stop;
    std::thread thread([&] {
        const IoCancelScope scope(stop.get_token());
        char byte = 0;
        DWORD read = 0;
        started.Set();
        if (!ReadFile(reader.Get(), &byte, 1, &read, nullptr)) error = GetLastError();
        finished.Set();
    });
    CHECK(started.Wait());
    while (true) { // ReadFile で待ち始めるまで待つ
        BOOL pending = FALSE;
        if (GetThreadIOPendingFlag(thread.native_handle(), &pending) && pending) break;
        std::this_thread::yield();
    }
    stop.request_stop();
    CHECK(finished.Wait(2000));
    writer.Get(); // 書き込み側を開いたままにする
    DWORD written = 0;
    if (!finished.Wait(0)) WriteFile(writer.Get(), "x", 1, &written, nullptr);
    thread.join();
    CHECK_EQ(error, static_cast<DWORD>(ERROR_OPERATION_ABORTED));
}
