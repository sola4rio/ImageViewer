#include "core/notice.h"

namespace iv {

Notice MakeNotice(const NoticeState& state)
{
    Notice notice;
    if (!state.list && state.screen == Screen::Loading) {
        notice.cancel = state.loadingShown && (state.waitingForFolder || state.slow);
        notice.centered = notice.cancel;
        return notice;
    }
    if (!state.list && state.screen == Screen::Error) {
        if (!state.registered) return notice;
        notice.centered = notice.reload = true;
        notice.signIn = state.pageError == LoadError::Authentication;
        return notice;
    }
    notice.unfilter = state.list && state.filtered; // ほかの知らせを出している間も、解除できる
    if (state.reloading) {
        notice.text = state.progress.total > 1 ? NoticeText::Progress : NoticeText::Reloading;
        notice.cancel = true;
        return notice;
    }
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
