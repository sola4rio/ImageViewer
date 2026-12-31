#pragma once

#include "core/load_error.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace iv {

struct ReloadFolder {
    uint64_t id = 0;
    std::string connection; // サーバーかドライブ
};

// フォルダーの確認と再読み込みの順番(docs/spec.md 8.3)。
// 接続先ごとに最初の1件だけを確かめ、使えなければ、同じ接続先の残りは試さない。
class ReloadQueue {
public:
    // urgent は、ほかの確認を待たずに始める。shown は、利用者が求めたもので、進捗に数える。
    // 裏で確認中のものを利用者が求めたら、始め直す(前の確認は取り消すこと)
    void Add(ReloadFolder folder, bool urgent, bool shown);
    // 今から始めるもの。同時に読む数は、読む側で抑える
    std::vector<uint64_t> TakeReady();
    // 結果を伝える。接続先が使えないと分かったら、試さずにあきらめるものを返す
    std::vector<uint64_t> Finish(uint64_t id, LoadError error);
    // 待っているか実行中だったら true
    bool Cancel(uint64_t id);
    std::vector<uint64_t> CancelShown();

    size_t Count() const { return items_.size(); }
    bool Active(uint64_t id) const { return Find(id) != nullptr; }
    bool Shown(uint64_t id) const;
    bool Urgent(uint64_t id) const;
    struct Progress {
        size_t done = 0, total = 0, failed = 0;
        bool operator==(const Progress&) const = default;
    };
    // 利用者が求めた分。残っていなければ、すべて 0
    Progress ShownProgress() const { return progress_; }
    // 利用者が求めた2件以上が終わったら、その結果を1度だけ返す。中止したら返さない
    std::optional<Progress> TakeFinished() { return std::exchange(finished_, std::nullopt); }

private:
    struct Item {
        ReloadFolder folder;
        bool urgent = false, shown = false, started = false;
    };
    const Item* Find(uint64_t id) const;
    void Remove(uint64_t id);
    void Settle(const Item& item, bool failed);

    std::vector<Item> items_;
    std::map<std::string, bool> usable_; // 使えると分かった接続先
    Progress progress_;
    std::optional<Progress> finished_;
};

// 接続先のほかのフォルダーにも当てはまる失敗か
bool IsConnectionError(LoadError error);

// failures 回失敗した後の、次の自動再試行までの時間。もう試さないなら空(docs/spec.md 8.2)
std::optional<std::chrono::milliseconds> RetryDelay(LoadError error, int failures);

// 自動再試行の予定。接続先ごとにまとめて数える。
class RetrySchedule {
public:
    using Time = std::chrono::steady_clock::time_point;

    void Failed(const ReloadFolder& folder, LoadError error, Time now);
    void Succeeded(const ReloadFolder& folder);
    // 利用者が再読み込みを求めたので、回数を数え直す
    void Reset(const std::string& connection) { connections_.erase(connection); }
    std::vector<ReloadFolder> TakeDue(Time now);
    bool Pending() const;

private:
    struct Connection {
        int failures = 0; // 試し終えた回数
        Time due;
        std::vector<ReloadFolder> folders; // 空なら予定なし
    };
    std::map<std::string, Connection> connections_;
};

} // namespace iv
