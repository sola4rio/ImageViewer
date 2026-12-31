#include "platform/group_runner.h"

#include "platform/win_error.h"

#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

namespace iv {

struct GroupRunner::State {
    struct Running {
        uint64_t id = 0;
        std::stop_source stop;
        bool abandoned = false; // 取り消した。戻ってきたスレッドは、そのまま終わる
    };
    struct Group {
        std::deque<Job> queue;
        std::vector<std::shared_ptr<Running>> running;
        size_t threads = 0; // 取り消した仕事のスレッドは数えない
    };

    std::mutex mutex;
    std::condition_variable finished;
    std::map<std::wstring, Group> groups;
    size_t threads = 0, urgentThreads = 0; // 1つの組で同時に実行する数
    size_t alive = 0;
    bool closing = false;

    // ---- ここから下は mutex を持って呼ぶ

    static void Start(const std::shared_ptr<State>& self, const std::wstring& name, Group& group)
    {
        if (group.queue.empty() || group.threads >= (group.queue.front().urgent ? self->urgentThreads : self->threads)) return;
        try {
            std::thread(Work, self, name).detach();
        } catch (const std::system_error&) {
            LogFailure("std::thread", GetLastError());
            if (group.threads == 0) throw; // ほかのスレッドがあれば、それが続けて処理する
            return;
        }
        ++group.threads;
        ++self->alive;
    }

    static void Cancel(const std::shared_ptr<State>& self, std::span<const uint64_t> ids)
    {
        for (auto& [name, group] : self->groups) {
            std::erase_if(group.queue, [ids](const Job& job) { return std::ranges::binary_search(ids, job.id); });
            size_t freed = 0;
            for (const auto& running : group.running) {
                if (running->abandoned || !std::ranges::binary_search(ids, running->id)) continue;
                running->abandoned = true;
                --group.threads;
                ++freed;
                running->stop.request_stop();
            }
            for (; freed > 0; --freed) Start(self, name, group);
        }
    }

    static void Work(std::shared_ptr<State> self, std::wstring name) noexcept
    {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) LogFailure("CoInitializeEx", static_cast<DWORD>(com));
        std::unique_lock lock(self->mutex);
        Group& group = self->groups[name]; // map なので、場所は変わらない。組は消さない
        bool abandoned = false;
        while (!self->closing && !abandoned && !group.queue.empty()) {
            try {
                const auto running = std::make_shared<Running>();
                group.running.push_back(running);
                Job job = std::move(group.queue.front());
                group.queue.pop_front();
                running->id = job.id;
                lock.unlock();
                try {
                    job.run(running->stop.get_token());
                } catch (const std::exception& e) {
                    LogFailure(e.what(), 0);
                } catch (...) {
                    LogFailure("GroupRunner: unknown exception", 0);
                }
                job.run = nullptr; // ロックの外で破棄する
                lock.lock();
                std::erase(group.running, running);
                abandoned = running->abandoned;
            } catch (const std::bad_alloc&) { // 仕事は残っている。空くのを少し待つ
                self->finished.wait_for(lock, std::chrono::milliseconds(100));
            }
        }
        if (!abandoned) --group.threads;
        --self->alive;
        self->finished.notify_all();
        lock.unlock();
        if (SUCCEEDED(com)) CoUninitialize();
    }
};

GroupRunner::GroupRunner(size_t threads, size_t urgentThreads) : state_(std::make_shared<State>())
{
    state_->threads = threads;
    state_->urgentThreads = std::max(threads, urgentThreads);
}

GroupRunner::~GroupRunner()
{
    std::unique_lock lock(state_->mutex);
    state_->closing = true;
    for (auto& [name, group] : state_->groups)
        for (const auto& running : group.running) running->stop.request_stop();
    state_->finished.wait_for(lock, std::chrono::milliseconds(800), [this] { return state_->alive == 0; });
}

void GroupRunner::Submit(Job job)
{
    const std::scoped_lock lock(state_->mutex);
    State::Cancel(state_, std::span(&job.id, 1));
    const std::wstring name = job.group;
    State::Group& group = state_->groups[name];
    const uint64_t id = job.id;
    if (job.urgent) group.queue.push_front(std::move(job));
    else group.queue.push_back(std::move(job));
    try {
        State::Start(state_, name, group);
    } catch (...) {
        std::erase_if(group.queue, [id](const Job& queued) { return queued.id == id; });
        throw;
    }
}

void GroupRunner::Cancel(std::span<const uint64_t> ids)
{
    const std::scoped_lock lock(state_->mutex);
    State::Cancel(state_, ids);
}

} // namespace iv
