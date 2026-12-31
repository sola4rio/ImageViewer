#include "platform/group_runner.h"
#include "platform/handles.h"
#include "test.h"
#include "wait_until.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

using namespace iv;
using namespace iv::test;
using namespace std::chrono_literals;

namespace {

struct Event {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Event() { CloseHandle(handle); }
    void Set() const { SetEvent(handle); }
    void Wait() const { WaitForSingleObject(handle, 10000); }
};

struct Record {
    std::mutex mutex;
    std::vector<uint64_t> ids;
    void Add(uint64_t id) { const std::scoped_lock lock(mutex); ids.push_back(id); }
    std::vector<uint64_t> Get() { const std::scoped_lock lock(mutex); return ids; }
};

} // namespace

TEST(GroupsDoNotBlockEachOther)
{
    const auto release = std::make_shared<Event>();
    const auto done = std::make_shared<Record>();
    const auto stuck = std::make_shared<std::atomic<int>>(0);
    const auto wait = [=](const std::stop_token&) { ++*stuck; release->Wait(); };
    GroupRunner runner(2, 4);
    for (uint64_t id = 1; id <= 3; ++id) runner.Submit({id, L"nas", false, wait});
    runner.Submit({10, L"c:", false, [=](const std::stop_token&) { done->Add(10); }});
    CHECK(WaitUntil([&] { return done->Get().size() == 1 && *stuck == 2; }));
    // 急ぐ仕事は、応答を待っている仕事の後ろに並ばせない
    runner.Submit({11, L"nas", true, [=](const std::stop_token&) { done->Add(11); }});
    CHECK(WaitUntil([&] { return done->Get().size() == 2; }));
    release->Set();
    CHECK(WaitUntil([&] { return *stuck == 3; }));
}

TEST(CancelledJobGivesUpItsThread)
{
    const auto release = std::make_shared<Event>();
    const auto done = std::make_shared<Record>();
    const auto stopped = std::make_shared<std::atomic<bool>>(false), started = std::make_shared<std::atomic<bool>>(false);
    GroupRunner runner(1, 1);
    runner.Submit({1, L"nas", false, [=](const std::stop_token& stop) {
        *started = true;
        release->Wait(); // 中止を求めても、すぐには戻らない
        *stopped = stop.stop_requested();
        done->Add(1);
    }});
    CHECK(WaitUntil([&] { return started->load(); }));
    runner.Submit({2, L"nas", false, [=](const std::stop_token&) { done->Add(2); }});
    runner.Submit({3, L"nas", false, [=](const std::stop_token&) { done->Add(3); }});
    runner.Cancel(2);
    runner.Cancel(1);
    CHECK(WaitUntil([&] { return done->Get() == std::vector<uint64_t>{3}; }));
    release->Set();
    CHECK(WaitUntil([&] { return stopped->load(); }));
}

TEST(CancellingManyStartsNoneOfThem)
{
    // まとめて取り消す仕事を、取り消しの途中で始めない。残した仕事は続ける
    const auto release = std::make_shared<Event>();
    const auto done = std::make_shared<Record>();
    const auto started = std::make_shared<std::atomic<int>>(0);
    GroupRunner runner(2, 2);
    for (uint64_t id = 1; id <= 2; ++id) runner.Submit({id, L"nas", false, [=](const std::stop_token&) { ++*started; release->Wait(); }});
    CHECK(WaitUntil([&] { return *started == 2; }));
    std::vector<uint64_t> cancelled{1, 2};
    for (uint64_t id = 3; id <= 300; ++id) {
        runner.Submit({id, L"nas", false, [=](const std::stop_token&) { done->Add(id); }});
        if (id != 150 && id != 299) cancelled.push_back(id);
    }
    runner.Cancel(cancelled);
    CHECK(WaitUntil([&] { return done->Get().size() == 2; }));
    release->Set();
    runner.Submit({1000, L"nas", false, [=](const std::stop_token&) { done->Add(1000); }});
    CHECK(WaitUntil([&] { return done->Get().size() == 3; }));
    auto ids = done->Get();
    std::ranges::sort(ids);
    CHECK(ids == (std::vector<uint64_t>{150, 299, 1000}));
}

TEST(UrgentJobsRunFirst)
{
    const auto release = std::make_shared<Event>();
    const auto done = std::make_shared<Record>();
    GroupRunner runner(1, 1);
    runner.Submit({1, L"a", false, [=](const std::stop_token&) { release->Wait(); done->Add(1); }});
    for (uint64_t id = 2; id <= 4; ++id) runner.Submit({id, L"a", id == 4, [=](const std::stop_token&) { done->Add(id); }});
    release->Set();
    CHECK(WaitUntil([&] { return done->Get().size() == 4; }));
    const auto order = done->Get();
    CHECK(std::ranges::find(order, 4u) < std::ranges::find(order, 2u));
    CHECK(std::ranges::find(order, 2u) < std::ranges::find(order, 3u));
}
