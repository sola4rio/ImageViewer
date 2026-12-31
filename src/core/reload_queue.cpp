#include "core/reload_queue.h"

#include <algorithm>
#include <iterator>

namespace iv {

const ReloadQueue::Item* ReloadQueue::Find(uint64_t id) const
{
    const auto it = std::ranges::find_if(items_, [id](const Item& item) { return item.folder.id == id; });
    return it == items_.end() ? nullptr : &*it;
}

bool ReloadQueue::Shown(uint64_t id) const
{
    const Item* item = Find(id);
    return item && item->shown;
}

bool ReloadQueue::Urgent(uint64_t id) const
{
    const Item* item = Find(id);
    return item && item->urgent;
}

void ReloadQueue::Add(ReloadFolder folder, bool urgent, bool shown)
{
    if (Item* item = const_cast<Item*>(Find(folder.id))) {
        if (shown && !item->shown) {
            ++progress_.total;
            item->started = false; // 裏での確認が応答を待っていることがあるので、始め直す
        }
        item->urgent |= urgent;
        item->shown |= shown;
        return;
    }
    items_.push_back({std::move(folder), urgent, shown, false});
    if (shown) ++progress_.total;
}

std::vector<uint64_t> ReloadQueue::TakeReady()
{
    // 確保に失敗しても途中の状態を残さないよう、集め終えてから印を付ける
    std::vector<uint64_t> ready;
    std::vector<Item*> starting;
    ready.reserve(items_.size());
    starting.reserve(items_.size());
    std::map<std::string, bool> checking; // 確認中の接続先
    for (const Item& item : items_)
        if (item.started && !item.urgent) checking[item.folder.connection] = true;
    for (Item& item : items_) {
        if (item.started) continue;
        if (!item.urgent && !usable_.contains(item.folder.connection)) {
            bool& busy = checking[item.folder.connection];
            if (busy) continue;
            busy = true;
        }
        ready.push_back(item.folder.id);
        starting.push_back(&item);
    }
    for (Item* item : starting) item->started = true;
    return ready;
}

void ReloadQueue::Settle(const Item& item, bool failed)
{
    if (!item.shown) return;
    ++progress_.done;
    if (failed) ++progress_.failed;
}

void ReloadQueue::Remove(uint64_t id)
{
    const auto it = std::ranges::find_if(items_, [id](const Item& item) { return item.folder.id == id; });
    const std::string connection = std::move(it->folder.connection);
    items_.erase(it);
    // 接続先の分がなくなったら、次はもう一度確かめる
    if (std::ranges::none_of(items_, [&](const Item& item) { return item.folder.connection == connection; })) usable_.erase(connection);
    if (std::ranges::none_of(items_, &Item::shown)) progress_ = {};
}

std::vector<uint64_t> ReloadQueue::Finish(uint64_t id, LoadError error)
{
    const Item* item = Find(id);
    if (!item) return {};
    const std::string connection = item->folder.connection;
    std::vector<uint64_t> given;
    given.reserve(items_.size());
    if (!IsConnectionError(error)) usable_[connection] = true;
    Settle(*item, error != LoadError::None); // ここから先は失敗しない
    if (IsConnectionError(error)) {
        usable_.erase(connection);
        for (const Item& other : items_) {
            if (other.folder.id == id || other.folder.connection != connection) continue;
            given.push_back(other.folder.id);
            Settle(other, true);
        }
    }
    if (progress_.total > 1 && progress_.done == progress_.total) finished_ = progress_;
    Remove(id);
    for (const uint64_t other : given) Remove(other);
    return given;
}

bool ReloadQueue::Cancel(uint64_t id)
{
    const Item* item = Find(id);
    if (!item) return false;
    if (item->shown) --progress_.total;
    Remove(id);
    return true;
}

std::vector<uint64_t> ReloadQueue::CancelShown()
{
    std::vector<uint64_t> cancelled;
    for (const Item& item : items_)
        if (item.shown) cancelled.push_back(item.folder.id);
    for (const uint64_t id : cancelled) Cancel(id);
    return cancelled;
}

bool IsConnectionError(LoadError error)
{
    return error == LoadError::Authentication || error == LoadError::Unreachable || error == LoadError::DriveMissing;
}

std::optional<std::chrono::milliseconds> RetryDelay(LoadError error, int failures)
{
    using namespace std::chrono_literals;
    if (error == LoadError::Unreachable && failures < 2) return failures == 0 ? 2s : 5s;
    if (error == LoadError::InUse && failures < 1) return 2s;
    return std::nullopt;
}

void RetrySchedule::Failed(const ReloadFolder& folder, LoadError error, Time now)
{
    Connection& connection = connections_[folder.connection];
    if (connection.folders.empty()) {
        const auto delay = RetryDelay(error, connection.failures);
        if (!delay) return;
        connection.due = now + *delay;
    } else if (!RetryDelay(error, 0)) {
        return;
    }
    if (std::ranges::find(connection.folders, folder.id, &ReloadFolder::id) == connection.folders.end()) connection.folders.push_back(folder);
}

void RetrySchedule::Succeeded(const ReloadFolder& folder)
{
    const auto it = connections_.find(folder.connection);
    if (it == connections_.end()) return;
    std::erase_if(it->second.folders, [&](const ReloadFolder& other) { return other.id == folder.id; });
    if (it->second.folders.empty()) connections_.erase(it);
}

std::vector<ReloadFolder> RetrySchedule::TakeDue(Time now)
{
    std::vector<ReloadFolder> due;
    for (auto& [name, connection] : connections_) {
        if (connection.folders.empty() || connection.due > now) continue;
        ++connection.failures;
        std::ranges::move(connection.folders, std::back_inserter(due));
        connection.folders.clear();
    }
    return due;
}

bool RetrySchedule::Pending() const
{
    return std::ranges::any_of(connections_, [](const auto& item) { return !item.second.folders.empty(); });
}

} // namespace iv
