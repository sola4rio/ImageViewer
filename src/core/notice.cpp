#include "core/notice.h"

namespace iv {

namespace {

// フォルダーを開いているか、終わったことを知らせる。ほかの知らせに任せるなら false
bool AnnounceOpening(const NoticeState& state, Notice& notice)
{
    if (!state.opening) return false;
    notice.text = NoticeText::Opening;
    notice.cancel = true;
    return true;
}

bool AnnounceCompletion(const NoticeState& state, Notice& notice)
{
    if (state.completion == CompletionState::None) return false;
    notice.text = NoticeText::Completed;
    notice.done = state.completion == CompletionState::Done;
    return true;
}

} // namespace

Notice MakeNotice(const NoticeState& state)
{
    Notice notice;
    if (!state.list && state.screen == Screen::Loading) {
        notice.cancel = state.loadingShown && (state.waitingForFolder || state.slow);
        notice.centered = notice.cancel;
        if (!notice.cancel && !state.waitingForFolder && !AnnounceOpening(state, notice)) AnnounceCompletion(state, notice); // めくったページを待つ間に、点滅させない
        return notice;
    }
    if (state.deletion != DeletionState::None && state.deletion != DeletionState::Asking) { // 今の操作への答えなので、失敗の画面でも出す
        notice.unfilter = state.list && state.filtered;
        notice.cancel = state.deletion == DeletionState::Checking || state.deletion == DeletionState::Running;
        switch (state.deletion) {
        case DeletionState::Checking: notice.text = NoticeText::MarksChecking; break;
        case DeletionState::Running: notice.text = NoticeText::Deleting; break;
        case DeletionState::Stopping: notice.text = NoticeText::DeleteStopping; break;
        case DeletionState::LinkRefused: notice.text = NoticeText::LinkRefused; break;
        default: notice.text = NoticeText::DeleteFinished; break;
        }
        return notice;
    }
    if (!state.list && state.screen == Screen::Error) {
        if (!state.registered) return notice;
        notice.centered = notice.reload = true;
        notice.signIn = state.pageError == LoadError::Authentication;
        return notice;
    }
    notice.unfilter = state.list && state.filtered; // ほかの知らせを出している間も、解除できる
    if (AnnounceOpening(state, notice)) return notice;
    if (state.reloading) {
        notice.text = state.progress.total > 1 ? NoticeText::Progress : NoticeText::Reloading;
        notice.cancel = true;
        return notice;
    }
    if (AnnounceCompletion(state, notice)) return notice;
    if (state.list && state.exported != ExportState::None) {
        notice.text = state.exported == ExportState::Running ? NoticeText::Exporting : state.exported == ExportState::Done ? NoticeText::Exported : NoticeText::ExportFailed;
        notice.cancel = state.exported == ExportState::Running;
        return notice;
    }
    if (state.list && state.noMatch) {
        notice.text = NoticeText::NoMatch;
        return notice;
    }
    if (state.list && state.orderLocked) {
        notice.text = state.filtered ? NoticeText::FilterLocked : NoticeText::OrderLocked;
        return notice;
    }
    const LoadError reason = state.list ? (state.signInNeeded ? LoadError::Authentication : LoadError::None) : state.folderError;
    if (reason == LoadError::None) {
        if (state.reducedShown && !state.list) {
            notice.text = NoticeText::Reduced;
            notice.reload = true;
        } else if (state.checking && !state.list) {
            notice.text = NoticeText::Checking;
        } else if (state.storage == StorageState::SaveFailed) {
            notice.text = NoticeText::SaveFailed;
        } else if (state.storage == StorageState::CopyUnavailable) {
            notice.text = NoticeText::CopyUnavailable;
            notice.settings = true;
        } else if (state.alreadyListed) { // 今の操作への答えなので、長く続く容量不足より先に出す
            notice.text = NoticeText::AlreadyListed;
            notice.dismiss = true;
        } else if (state.updateAvailable) { // 同じく「後で」で消せるので、消せない知らせより先に出す
            notice.text = state.updateNotOpened ? NoticeText::UpdateNotOpened : NoticeText::UpdateAvailable;
            notice.update = true;
        } else if (state.storage == StorageState::LowSpace) {
            notice.text = NoticeText::LowSpace;
        } else if (notice.unfilter) {
            notice.text = NoticeText::Filtered;
        }
        return notice;
    }
    notice.text = NoticeText::Reason;
    notice.reason = reason;
    notice.copy = state.fromCopy && !state.list;
    notice.reload = !state.list;
    notice.signIn = reason == LoadError::Authentication;
    return notice;
}

} // namespace iv
