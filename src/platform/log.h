#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace iv {

// 調査用ログ。書き込みは専用のスレッドで行う。書けなければ記録をあきらめ、アプリの動作は変えない。
// 作ってから破棄するまで、LogEvent と LogFailure の内容を受け取る。同時に作るのは1つだけ。
class Log {
public:
    struct Limits {
        uint64_t bytes = 10ull << 20; // 1ファイルの大きさ
        size_t files = 10;
    };
    struct Options {
        std::wstring folder;
        std::string header; // どのファイルも、この行から始める
        std::function<Limits()> limits; // 書き込みのスレッドで、最初に1回だけ呼ぶ。空なら既定値
        std::chrono::milliseconds repeatInterval = std::chrono::seconds(10); // 同じ内容が続いているとき、件数を書く間隔
        size_t maxQueuedBytes = 4u << 20; // 書き込みが追いつかないとき、これを超えた分は捨てて件数だけを残す
    };

    explicit Log(Options options);
    // 残りを書き終える。最大 500ms で終わる。
    ~Log();
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;

private:
    friend void LogEvent(std::string_view text) noexcept;
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

// 主な動作を記録する。UTF-8。パスワードを渡さない。どのスレッドからも呼べ、書き込みを待たない。
void LogEvent(std::string_view text) noexcept;

// 「Windows 10.0.26100, 16384 MB, 8 processors」
std::string DescribeSystem();

} // namespace iv
