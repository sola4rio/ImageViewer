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
    Checking,  // 複製を表示し、裏で保存場所を確かめている
    Reduced,   // 元の画像を読めず、縮小版を表示している
    LowSpace,         // ディスクの空きが少なく、複製をやめている
    CopyUnavailable,  // 複製先を使えない
    SaveFailed,       // 一覧を保存できない
    OrderLocked,      // 手動の順でないので、並べ替えられない
    FilterLocked,     // 絞り込んでいるので、並べ替えられない
    Filtered,         // 評価で絞り込んでいる
    NoMatch,          // 絞り込みに当てはまるフォルダーがない
    Exporting,        // 評価を書き出している
    Exported,
    ExportFailed,
    MarksChecking,    // 削除する画像を確かめている
    Deleting,
    DeleteStopping,
    DeleteFinished,
    LinkRefused,      // リンクに削除の印を付けようとした
    AlreadyListed,    // 追加しようとしたフォルダーが、すでに一覧にある
    Opening,          // 複数のフォルダーを開いている
    Completed,        // 複数のフォルダーを、開き終えたか読み直し終えた
    UpdateAvailable,  // 新しい版がある
    UpdateNotOpened,  // 更新の画面を開けなかった
};

// 画面に重ねて出す帯の内容。文もボタンもなければ、帯を出さない。
struct Notice {
    NoticeText text = NoticeText::None;
    LoadError reason = LoadError::None; // text が Reason のとき
    bool centered = false; // 画面の中央に出した文の下に置く。それ以外は、下部バーのすぐ上
    bool reload = false, signIn = false, cancel = false; // 出すボタン
    bool copy = false; // text が Reason のとき、手元の複製を表示している
    bool settings = false; // 設定画面を開くボタンを出す
    bool unfilter = false; // 絞り込みを解除するボタンを出す
    bool dismiss = false; // 登録済みのフォルダーを読み直すボタンと、知らせを閉じるボタンを出す
    bool done = false; // すべて成功した。緑の帯にする
    bool update = false; // 「更新」と「後で」のボタンを出す
    bool operator==(const Notice&) const = default;
    bool Empty() const { return text == NoticeText::None && !reload && !signIn && !cancel && !settings && !unfilter && !dismiss && !update; }
};

// 複製と保存の状態
enum class StorageState { Ok, LowSpace, CopyUnavailable, SaveFailed };

enum class ExportState { None, Running, Done, Failed };

// 複数のフォルダーを開き終えたか、読み直し終えた。Partly は、読めないものがあった
enum class CompletionState { None, Done, Partly };

// 印を付けた画像の削除。Asking は、確認画面を出している間
enum class DeletionState { None, Checking, Asking, Running, Stopping, Finished, LinkRefused };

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
    bool fromCopy = false;     // 表示中のフォルダーは、複製の記録で並べている
    bool checking = false;     // その確認が、すぐには終わらない
    bool reducedShown = false; // 元の画像を読めず、縮小版を表示している
    StorageState storage = StorageState::Ok;
    bool signInNeeded = false; // 一覧の中に、認証エラーのフォルダーがある
    bool orderLocked = false;  // 並べ替えられないときに、並べ替えようとした
    bool filtered = false;     // 評価で絞り込んでいる
    bool noMatch = false;      // その結果、1件も見えていない
    ExportState exported = ExportState::None; // 評価の書き出し
    DeletionState deletion = DeletionState::None;
    bool alreadyListed = false; // 登録済みのフォルダーを追加しようとした。閉じるまで続く
    bool opening = false;       // 複数のフォルダーを開いていて、すぐには終わらない
    CompletionState completion = CompletionState::None;
    bool updateAvailable = false; // 新しい版がある。「後で」を押すまで続く
    bool updateNotOpened = false; // その更新の画面を開けなかった
};

Notice MakeNotice(const NoticeState& state);

} // namespace iv
