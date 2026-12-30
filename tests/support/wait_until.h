#pragma once

#include <chrono>
#include <thread>

namespace iv::test {

// 条件の成立を、上限の時間まで待つ。
template <class Condition>
bool WaitUntil(Condition condition, std::chrono::milliseconds timeout = std::chrono::seconds(10))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1)); // 条件を確かめる間隔
    }
    return true;
}

} // namespace iv::test
