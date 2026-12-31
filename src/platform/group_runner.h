#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <string>

namespace iv {

// 仕事を組(接続先など)に分け、裏で実行する。応答しない組が、ほかの組を止めない。
class GroupRunner {
public:
    struct Job {
        uint64_t id = 0;
        std::wstring group;
        bool urgent = false; // ほかの仕事より先に始める
        std::function<void(const std::stop_token&)> run;
    };

    // 1つの組で同時に実行する数。urgent の仕事は、待たせないように urgentThreads まで増やす。
    explicit GroupRunner(size_t threads = 2, size_t urgentThreads = 4);
    // 中止を求め、最大 800ms だけ待つ。残ったスレッドは待たずに切り離す。
    ~GroupRunner();
    GroupRunner(const GroupRunner&) = delete;
    GroupRunner& operator=(const GroupRunner&) = delete;

    // 同じ番号の仕事があれば、取り消してから加える。
    void Submit(Job job);
    void Cancel(uint64_t id) { Cancel(std::span(&id, 1)); }
    // ids は昇順。1件ずつ取り消すと、次に取り消す仕事を始めてしまう
    void Cancel(std::span<const uint64_t> ids);

private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace iv
