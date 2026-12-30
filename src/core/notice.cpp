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
    if (state.reloading) {
        notice.text = state.progress.total > 1 ? NoticeText::Progress : NoticeText::Reloading;
        notice.cancel = true;
        return notice;
    }
    const LoadError reason = state.list ? (state.signInNeeded ? LoadError::Authentication : LoadError::None) : state.folderError;
    if (reason == LoadError::None) return notice;
    notice.text = NoticeText::Reason;
    notice.reason = reason;
    notice.reload = !state.list;
    notice.signIn = reason == LoadError::Authentication;
    return notice;
}

} // namespace iv
