#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>

#include <windows.h>

namespace iv {

// 最新の仕事だけを裏で実行する。新しい仕事を渡すと、前の仕事には中止を求める。
// 応答しない保存場所で前の仕事が止まらなくても、別のスレッドで続ける。
class LatestRunner {
public:
    using Task = std::function<void(const std::stop_token&)>;

    explicit LatestRunner(size_t maxThreads = 4);
    // 中止を求め、最大 800ms だけ待つ。残ったスレッドは待たずに切り離す。
    ~LatestRunner();
    LatestRunner(const LatestRunner&) = delete;
    LatestRunner& operator=(const LatestRunner&) = delete;

    void Submit(Task task);

private:
    struct State;
    static void Work(const std::shared_ptr<State>& state) noexcept;

    std::shared_ptr<State> state_;
};

// この範囲にある同期 I/O を、中止の要求で打ち切る。
class IoCancelScope {
public:
    explicit IoCancelScope(const std::stop_token& stop);
    ~IoCancelScope();
    IoCancelScope(const IoCancelScope&) = delete;
    IoCancelScope& operator=(const IoCancelScope&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace iv
