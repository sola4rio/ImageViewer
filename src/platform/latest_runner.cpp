#include "platform/latest_runner.h"

#include "platform/handles.h"
#include "platform/win_error.h"

#include <objbase.h>

#include <chrono>
#include <exception>
#include <thread>

namespace iv {

struct LatestRunner::State {
    std::mutex mutex;
    std::condition_variable wake, finished;
    std::optional<Task> pending;
    std::stop_source current; // 最新の仕事に対する中止の要求
    size_t maxThreads = 1, threads = 0, idle = 0;
    bool closing = false;
};

LatestRunner::LatestRunner(size_t maxThreads) : state_(std::make_shared<State>()) { state_->maxThreads = maxThreads; }

LatestRunner::~LatestRunner()
{
    std::optional<Task> dropped; // ロックの外で破棄する
    {
        const std::scoped_lock lock(state_->mutex);
        state_->closing = true;
        dropped.swap(state_->pending);
    }
    state_->current.request_stop();
    state_->wake.notify_all();
    std::unique_lock lock(state_->mutex);
    state_->finished.wait_for(lock, std::chrono::milliseconds(800), [this] { return state_->threads == 0; });
}

void LatestRunner::Submit(Task task)
{
    std::optional<Task> next(std::move(task));
    std::stop_source previous;
    {
        const std::scoped_lock lock(state_->mutex);
        if (state_->idle == 0 && state_->threads < state_->maxThreads) {
            try {
                std::thread(Work, state_).detach();
                ++state_->threads;
            } catch (const std::system_error&) {
                LogFailure("std::thread", GetLastError());
                if (state_->threads == 0) throw;
            }
        }
        next.swap(state_->pending);
        previous = std::exchange(state_->current, std::stop_source());
    }
    previous.request_stop();
    state_->wake.notify_one();
}

void LatestRunner::Work(const std::shared_ptr<State>& state) noexcept
{
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) LogFailure("CoInitializeEx", static_cast<DWORD>(com));
    while (true) {
        std::optional<Task> task;
        std::stop_token stop;
        {
            std::unique_lock lock(state->mutex);
            ++state->idle;
            state->wake.wait(lock, [&state] { return state->closing || state->pending; });
            --state->idle;
            if (state->closing) break;
            task.swap(state->pending);
            stop = state->current.get_token();
        }
        try {
            (*task)(stop);
        } catch (const std::exception& e) {
            LogFailure(e.what(), 0);
        } catch (...) {
            LogFailure("LatestRunner: unknown exception", 0);
        }
    }
    if (SUCCEEDED(com)) CoUninitialize();
    const std::scoped_lock lock(state->mutex);
    --state->threads;
    state->finished.notify_all();
}

struct IoCancelScope::Impl {
    struct Cancel {
        HANDLE thread;
        void operator()() const noexcept { CancelSynchronousIo(thread); } // 待ちがなければ失敗するだけ
    };

    explicit Impl(const std::stop_token& stop)
        : thread(OpenThread(THREAD_TERMINATE, FALSE, GetCurrentThreadId())), callback(stop, Cancel{thread.Get()}) {}

    UniqueHandle thread; // callback より後に破棄する
    std::stop_callback<Cancel> callback;
};

IoCancelScope::IoCancelScope(const std::stop_token& stop)
{
    if (stop.stop_possible()) impl_ = std::make_unique<Impl>(stop);
}

IoCancelScope::~IoCancelScope() = default;

} // namespace iv
