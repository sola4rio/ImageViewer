#pragma once

#include "core/folder_records.h"
#include "core/saved_state.h"
#include "core/settings.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace iv {

// フォルダーの一覧、設定、フォルダーの記録を、裏のスレッドで読み書きする。
class StateStore {
public:
    // folder がなければ、保存するときに作る。すべてを読み終えたら、ワーカースレッドから loaded を呼ぶ。
    StateStore(std::wstring folder, std::function<void()> loaded, std::chrono::milliseconds retryInterval = std::chrono::seconds(60),
               std::chrono::milliseconds exitTimeout = std::chrono::milliseconds(800));
    // 保存を待っている内容を書き終える。最大 exitTimeout で終わる。
    ~StateStore();
    StateStore(const StateStore&) = delete;
    StateStore& operator=(const StateStore&) = delete;

    // 読み終えていれば、それぞれ1回だけ返す。
    std::optional<SavedState> TakeLoaded();
    std::optional<Settings> TakeSettings();
    std::optional<std::vector<FolderRecord>> TakeRecords(); // 壊れていたら、読めた分だけ
    // 続けて呼ぶと、最後の内容だけを書く。失敗したら前回のファイルを残し、間隔をおいて試し直す。
    void Save(const SavedState& state);
    void SaveSettings(const Settings& settings);
    void SaveRecords(const std::vector<FolderRecord>& records);
    // 壊れたときに残した控えを消す。消せなければ、間隔をおいて試し直す
    void RemoveDamagedRecords();
    // 直前の保存に失敗し、試し直すのを待っている
    bool Failing() const { return StateFailing() || SettingsFailing() || RecordsFailing(); }
    bool StateFailing() const;
    bool SettingsFailing() const;
    bool RecordsFailing() const;
    // 待っている保存を、間隔をおかずにすぐ試す。timeout までに書き終えたら true
    bool Flush(std::chrono::milliseconds timeout);

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

// 設定などを保存する場所。%LOCALAPPDATA%\ImageViewer。取得できなければ空
std::wstring DefaultStateFolder();
// 保存した設定だけを読む。StateStore の準備を待てない、調査用ログのためのもの
Settings ReadSettings(const std::wstring& folder);

} // namespace iv
