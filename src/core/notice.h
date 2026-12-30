#pragma once

#include "core/load_error.h"
#include "core/reload_queue.h"
#include "core/viewer_state.h"

namespace iv {

enum class NoticeText {
    None,
    Reason,    // 失敗の理由
    Reloading, // 再読み込み中
    Progress,  // 「12/40 完了、失敗 2」
};

// 画面に重ねて出す帯の内容。文もボタンもなければ、帯を出さない。
struct Notice {
    NoticeText text = NoticeText::None;
    LoadError reason = LoadError::None; // text が Reason のとき
    bool centered = false; // 画面の中央に出した文の下に置く。それ以外は、下部バーのすぐ上
    bool reload = false, signIn = false, cancel = false; // 出すボタン
    bool operator==(const Notice&) const = default;
    bool Empty() const { return text == NoticeText::None && !reload && !signIn && !cancel; }
};

struct NoticeState {
    bool list = false; // 一覧モード
    Screen screen = Screen::Welcome;
    LoadError pageError = LoadError::None;   // screen が Error のときの理由
    bool registered = false;                 // 表示中のフォルダーが一覧にある
    LoadError folderError = LoadError::None; // 前の内容を表示したまま、確認に失敗している
    bool loadingShown = false;     // 「読み込み中」を表示している
    bool waitingForFolder = false; // ファイルの一覧を待っている
    bool slow = false;             // 長い間、応答がない
    bool reloading = false;        // 利用者が求めた再読み込みが、すぐには終わらない
    ReloadQueue::Progress progress;
    bool signInNeeded = false; // 一覧の中に、認証エラーのフォルダーがある
};

Notice MakeNotice(const NoticeState& state);

} // namespace iv
