#pragma once

#include "core/saved_state.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace iv {

// フォルダーの一覧を、裏のスレッドで読み書きする。
class StateStore {
public:
    // folder がなければ、保存するときに作る。読み終えたら、ワーカースレッドから loaded を呼ぶ。
    StateStore(std::wstring folder, std::function<void()> loaded, std::chrono::milliseconds retryInterval = std::chrono::seconds(60));
    // 保存を待っている内容を書き終える。最大 800ms で終わる。
    ~StateStore();
    StateStore(const StateStore&) = delete;
    StateStore& operator=(const StateStore&) = delete;

    // 読み終えていれば、1回だけ返す。
    std::optional<SavedState> TakeLoaded();
    // 続けて呼ぶと、最後の内容だけを書く。失敗したら前回のファイルを残し、間隔をおいて試し直す。
    void Save(const SavedState& state);
    // 直前の保存に失敗し、試し直すのを待っている
    bool Failing() const;
    // 待っている保存を、間隔をおかずにすぐ試す。timeout までに書き終えたら true
    bool Flush(std::chrono::milliseconds timeout);

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

// 設定などを保存する場所。%LOCALAPPDATA%\ImageViewer。取得できなければ空
std::wstring DefaultStateFolder();

} // namespace iv
