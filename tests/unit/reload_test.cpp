#include "core/folder_diff.h"
#include "core/notice.h"
#include "core/reload_queue.h"
#include "test.h"

using namespace iv;
using namespace std::chrono_literals;

namespace {

std::vector<PageInfo> Pages(std::initializer_list<PageInfo> pages) { return pages; }
constexpr size_t kNone = FolderDiff::kNone;

using Ids = std::vector<uint64_t>;

ReloadQueue Make(std::initializer_list<std::pair<uint64_t, const char*>> folders, bool shown = true)
{
    ReloadQueue queue;
    for (const auto& [id, connection] : folders) queue.Add({id, connection}, false, shown);
    return queue;
}

} // namespace

TEST(DiffFindsAddedRemovedAndUpdated)
{
    const auto before = Pages({{"1", 10, false, 5}, {"2", 10, false, 5}, {"3", 10, false, 5}, {"4", 10, false, 5}});
    const auto after = Pages({{"0", 10, false, 5}, {"1", 10, false, 5}, {"3", 10, false, 6}, {"4", 11, false, 5}});
    const FolderDiff diff = CompareFolders(before, after);
    CHECK(diff.previous == (std::vector<size_t>{kNone, 0, kNone, kNone}));
    CHECK(!diff.same);
}

TEST(DiffOfSameFolder)
{
    const auto pages = Pages({{"1", 10, false, 5}, {"2", 10, false, 5}});
    CHECK(CompareFolders(pages, pages).same);
    CHECK(CompareFolders({}, {}).same);
    CHECK(!CompareFolders(pages, Pages({{"1", 10, false, 5}})).same); // 末尾の削除だけ
    CHECK(!CompareFolders(pages, {}).same);
    // クラウドのファイルが手元に来ても、中身は変わらない。先読みの対象は変わる
    const FolderDiff downloaded = CompareFolders(Pages({{"1", 10, true, 5}}), Pages({{"1", 10, false, 5}}));
    CHECK(!downloaded.same && downloaded.previous == (std::vector<size_t>{0}));
}

TEST(EachConnectionIsCheckedOnceFirst)
{
    ReloadQueue queue = Make({{1, "nas"}, {2, "nas"}, {3, "nas"}, {4, "c:"}, {5, "c:"}});
    CHECK(queue.TakeReady() == (Ids{1, 4})); // 接続先ごとに1件だけ確かめる
    CHECK(queue.TakeReady().empty());
    CHECK(queue.Finish(1, LoadError::Unreachable) == (Ids{2, 3})); // 同じ接続先の残りは試さない
    CHECK(queue.Finish(4, LoadError::NotFound).empty()); // フォルダーがないだけなら、接続先は使える
    CHECK(queue.TakeReady() == (Ids{5}));
    const auto p = queue.ShownProgress();
    CHECK(p.total == 5 && p.done == 4 && p.failed == 4);
    CHECK(queue.Finish(5, LoadError::None).empty());
    CHECK_EQ(queue.ShownProgress().total, 0u); // 終わったら、次は最初から数える
}

TEST(FailureAfterCheckGivesUpTheRest)
{
    ReloadQueue queue = Make({{1, "nas"}, {2, "nas"}, {3, "nas"}});
    CHECK(queue.TakeReady() == (Ids{1}));
    CHECK(queue.Finish(1, LoadError::None).empty());
    CHECK(queue.TakeReady() == (Ids{2, 3}));
    CHECK(queue.Finish(2, LoadError::Authentication) == (Ids{3}));
    CHECK(!queue.Active(3));
    CHECK(queue.Finish(3, LoadError::None).empty()); // あきらめた後に届いた結果
    queue.Add({4, "nas"}, false, true); // 次は、もう一度1件だけ確かめる
    queue.Add({5, "nas"}, false, true);
    CHECK(queue.TakeReady() == (Ids{4}));
}

TEST(UrgentFolderDoesNotWait)
{
    ReloadQueue queue = Make({{1, "nas"}, {2, "nas"}}, false);
    CHECK(queue.TakeReady() == (Ids{1}));
    queue.Add({2, "nas"}, true, true); // 待っているものを、急ぐものに変える
    CHECK(queue.TakeReady() == (Ids{2}));
    CHECK(queue.Shown(2) && !queue.Shown(1));
    CHECK_EQ(queue.ShownProgress().total, 1u);
    queue.Add({1, "nas"}, true, true); // 裏での確認は応答を待っていることがあるので、始め直す
    CHECK(queue.TakeReady() == (Ids{1}) && queue.Shown(1));
    queue.Add({1, "nas"}, true, true); // もう一度求めても、二重に始めない
    CHECK(queue.TakeReady().empty());
    CHECK_EQ(queue.ShownProgress().total, 2u);
}

TEST(CancelKeepsQuietWork)
{
    ReloadQueue queue = Make({{1, "nas"}, {2, "nas"}, {3, "c:"}});
    queue.Add({9, "d:"}, false, false);
    queue.TakeReady();
    CHECK(queue.CancelShown() == (Ids{1, 2, 3}));
    CHECK(!queue.Active(1) && queue.Active(9));
    CHECK_EQ(queue.ShownProgress().total, 0u);
    CHECK(queue.Cancel(9) && !queue.Cancel(9));
    queue.Add({2, "nas"}, false, true); // 中止した後も、もう一度始められる
    CHECK(queue.TakeReady() == (Ids{2}));
}

TEST(CancelledCheckLetsNextOneStart)
{
    ReloadQueue queue = Make({{1, "nas"}, {2, "nas"}});
    CHECK(queue.TakeReady() == (Ids{1}));
    queue.Cancel(1); // 確認中のフォルダーを一覧から外した
    CHECK(queue.TakeReady() == (Ids{2}));
    const auto p = queue.ShownProgress();
    CHECK(p.total == 1 && p.done == 0);
}

TEST(RetriesAreLimited)
{
    const auto start = std::chrono::steady_clock::time_point{} + 100s;
    RetrySchedule retry;
    retry.Failed({1, "nas"}, LoadError::Unreachable, start);
    retry.Failed({2, "nas"}, LoadError::Unreachable, start); // 同じ接続先は、まとめて1回と数える
    CHECK(retry.Pending() && retry.TakeDue(start + 1900ms).empty());
    CHECK_EQ(retry.TakeDue(start + 2s).size(), 2u);
    CHECK(!retry.Pending());
    retry.Failed({1, "nas"}, LoadError::Unreachable, start + 3s);
    CHECK(retry.TakeDue(start + 7900ms).empty());
    CHECK_EQ(retry.TakeDue(start + 8s).size(), 1u);
    retry.Failed({1, "nas"}, LoadError::Unreachable, start + 9s);
    CHECK(!retry.Pending()); // 2回であきらめる
    retry.Reset("nas"); // 利用者が再読み込みしたら、また2回試す
    retry.Failed({1, "nas"}, LoadError::Unreachable, start + 20s);
    CHECK(retry.Pending());
}

TEST(OnlyTemporaryFailuresAreRetried)
{
    CHECK(RetryDelay(LoadError::Unreachable, 0) == 2s && RetryDelay(LoadError::Unreachable, 1) == 5s && !RetryDelay(LoadError::Unreachable, 2));
    CHECK(RetryDelay(LoadError::InUse, 0) == 2s && !RetryDelay(LoadError::InUse, 1));
    for (const LoadError error : {LoadError::None, LoadError::Authentication, LoadError::DriveMissing, LoadError::Download, LoadError::AccessDenied,
                                  LoadError::NotFound, LoadError::ReadFailed, LoadError::BadImage, LoadError::Cancelled})
        CHECK(!RetryDelay(error, 0)); // 認証エラーを繰り返すと、アカウントがロックされる
}

TEST(SuccessStopsRetryOfThatFolder)
{
    const auto start = std::chrono::steady_clock::time_point{} + 100s;
    RetrySchedule retry;
    retry.Failed({1, "c:"}, LoadError::InUse, start);
    retry.Succeeded({2, "c:"}); // ほかのフォルダーの成功では、取り消さない
    CHECK(retry.Pending());
    retry.Succeeded({1, "c:"});
    CHECK(!retry.Pending());
}

TEST(ReloadReportsWhenAllAreDone)
{
    using Progress = ReloadQueue::Progress;
    ReloadQueue queue;
    queue.Add({1, "a"}, true, true);
    CHECK(queue.Finish(1, LoadError::None).empty() && !queue.TakeFinished()); // 1件だけなら、知らせない
    for (const uint64_t id : {1, 2, 3}) queue.Add({id, "a"}, true, true);
    queue.Add({4, "b"}, true, false);
    queue.Finish(1, LoadError::None);
    queue.Finish(2, LoadError::NotFound);
    CHECK(!queue.TakeFinished());
    queue.Finish(3, LoadError::None); // 裏での確認は待たない
    CHECK(queue.TakeFinished() == (Progress{3, 3, 1}));
    CHECK(!queue.TakeFinished());
    queue.Finish(4, LoadError::None);
    CHECK(!queue.TakeFinished());

    for (const uint64_t id : {1, 2, 3}) queue.Add({id, "a"}, false, true);
    queue.TakeReady();
    CHECK_EQ(queue.Finish(1, LoadError::Unreachable).size(), 2u); // 残りは試さない
    CHECK(queue.TakeFinished() == (Progress{3, 3, 3}));

    for (const uint64_t id : {1, 2, 3}) queue.Add({id, "a"}, true, true);
    queue.Finish(1, LoadError::None);
    queue.Finish(2, LoadError::None);
    queue.CancelShown(); // 中止したら、知らせない
    CHECK(!queue.TakeFinished());
}

TEST(NoticeForOpening)
{
    Notice opening{NoticeText::Opening}, completed{NoticeText::Completed}, partly{NoticeText::Completed};
    opening.cancel = true;
    completed.done = true;
    NoticeState s;
    s.registered = s.alreadyListed = true;
    s.screen = Screen::Page;
    s.completion = CompletionState::Done;
    CHECK(MakeNotice(s) == completed); // 登録済みの知らせは、その後に出す
    s.completion = CompletionState::Partly;
    CHECK(MakeNotice(s) == partly);
    s.opening = true;
    CHECK(MakeNotice(s) == opening);
    s.screen = Screen::Loading; // めくったページを待つ間も、消さない
    CHECK(MakeNotice(s) == opening);
    s.waitingForFolder = true;
    CHECK(MakeNotice(s) == Notice{});
    s.loadingShown = true; // 最初のフォルダーを待っている
    CHECK(MakeNotice(s) == (Notice{NoticeText::None, LoadError::None, true, false, false, true}));
    s = {};
    s.list = s.filtered = true;
    s.completion = CompletionState::Done;
    completed.unfilter = true;
    CHECK(MakeNotice(s) == completed);
    s.reloading = true;
    s.progress = {0, 2, 0};
    CHECK(MakeNotice(s).text == NoticeText::Progress);
}

TEST(NoticeForViewer)
{
    NoticeState s;
    s.registered = true;
    s.screen = Screen::Page;
    CHECK(MakeNotice(s) == Notice{});
    s.folderError = LoadError::Unreachable; // 前の内容を表示し続けている
    CHECK(MakeNotice(s) == (Notice{NoticeText::Reason, LoadError::Unreachable, false, true, false, false}));
    s.folderError = LoadError::Authentication;
    CHECK(MakeNotice(s) == (Notice{NoticeText::Reason, LoadError::Authentication, false, true, true, false}));
    s.reloading = true;
    s.progress = {0, 1, 0};
    CHECK(MakeNotice(s) == (Notice{NoticeText::Reloading, LoadError::None, false, false, false, true}));
    s.progress = {3, 9, 1};
    CHECK(MakeNotice(s) == (Notice{NoticeText::Progress, LoadError::None, false, false, false, true}));
}

TEST(NoticeForErrorAndLoading)
{
    NoticeState s;
    s.screen = Screen::Error;
    s.pageError = LoadError::NoImages;
    CHECK(MakeNotice(s) == Notice{}); // 一覧にないフォルダーは、読み直せない
    s.registered = true;
    CHECK(MakeNotice(s) == (Notice{NoticeText::None, LoadError::None, true, true, false, false}));
    s.pageError = LoadError::Authentication;
    CHECK(MakeNotice(s) == (Notice{NoticeText::None, LoadError::None, true, true, true, false}));
    s.screen = Screen::Loading;
    CHECK(MakeNotice(s) == Notice{}); // めくるたびにボタンを点滅させない
    s.waitingForFolder = true;
    CHECK(MakeNotice(s) == Notice{}); // 「読み込み中」を出すまでは待つ
    s.loadingShown = true;
    CHECK(MakeNotice(s) == (Notice{NoticeText::None, LoadError::None, true, false, false, true}));
    s.waitingForFolder = false;
    CHECK(MakeNotice(s) == Notice{});
    s.slow = true;
    CHECK(MakeNotice(s) == (Notice{NoticeText::None, LoadError::None, true, false, false, true}));
}

TEST(NoticeForList)
{
    NoticeState s;
    s.list = true;
    s.screen = Screen::Error;
    s.pageError = LoadError::NotFound;
    s.registered = true;
    CHECK(MakeNotice(s) == Notice{}); // タイルに理由が出る
    s.signInNeeded = true;
    CHECK(MakeNotice(s) == (Notice{NoticeText::Reason, LoadError::Authentication, false, false, true, false}));
    s.reloading = true;
    s.progress = {0, 12, 0};
    CHECK(MakeNotice(s) == (Notice{NoticeText::Progress, LoadError::None, false, false, false, true}));
}

TEST(NoticeForFilter)
{
    NoticeState s;
    s.list = s.filtered = true;
    const auto expected = [](NoticeText text) {
        Notice notice{text};
        notice.unfilter = true;
        return notice;
    };
    CHECK(MakeNotice(s) == expected(NoticeText::Filtered));
    s.storage = StorageState::LowSpace; // ほかの知らせを出している間も、解除できる
    CHECK(MakeNotice(s) == expected(NoticeText::LowSpace));
    s.orderLocked = true;
    CHECK(MakeNotice(s) == expected(NoticeText::FilterLocked));
    s.noMatch = true; // 並べ替えられない理由より、何も見えない理由を優先する
    CHECK(MakeNotice(s) == expected(NoticeText::NoMatch));
    s.exported = ExportState::Done;
    CHECK(MakeNotice(s) == expected(NoticeText::Exported));
    s.exported = ExportState::Failed;
    CHECK(MakeNotice(s) == expected(NoticeText::ExportFailed));
    s.exported = ExportState::Running;
    Notice running = expected(NoticeText::Exporting);
    running.cancel = true;
    CHECK(MakeNotice(s) == running);
    s = {};
    s.filtered = true;
    s.registered = true;
    s.screen = Screen::Page;
    CHECK(MakeNotice(s) == Notice{}); // 閲覧中は出さない
}

TEST(NoticeForUpdate)
{
    Notice available{NoticeText::UpdateAvailable}, notOpened{NoticeText::UpdateNotOpened};
    available.update = notOpened.update = true;
    NoticeState s;
    s.updateAvailable = true;
    s.list = true; // 起動した直後の、空の一覧でも出す
    CHECK(MakeNotice(s) == available);
    s.updateNotOpened = true;
    CHECK(MakeNotice(s) == notOpened);
    s.updateNotOpened = false;
    s.storage = StorageState::LowSpace; // 長く続くので、更新を隠さない
    CHECK(MakeNotice(s) == available);
    s.filtered = true; // 絞り込みは、更新を知らせている間も解除できる
    available.unfilter = true;
    CHECK(MakeNotice(s) == available);
    for (const StorageState storage : {StorageState::CopyUnavailable, StorageState::SaveFailed}) {
        s.storage = storage;
        CHECK(!MakeNotice(s).update);
    }
    s.storage = StorageState::Ok;
    s.alreadyListed = true; // 今の操作への答えが先
    CHECK(MakeNotice(s).text == NoticeText::AlreadyListed && !MakeNotice(s).update);
    s.alreadyListed = false;
    s.signInNeeded = true;
    CHECK(MakeNotice(s).signIn && !MakeNotice(s).update);
    s = {};
    s.updateAvailable = s.registered = true;
    s.screen = Screen::Page;
    available.unfilter = false;
    CHECK(MakeNotice(s) == available);
    s.screen = Screen::Error;
    CHECK(!MakeNotice(s).update);
}

TEST(NoticeForAlreadyListed)
{
    NoticeState s;
    s.registered = s.alreadyListed = true;
    s.screen = Screen::Page;
    Notice expected{NoticeText::AlreadyListed};
    expected.dismiss = true;
    CHECK(!expected.Empty());
    for (const StorageState storage : {StorageState::Ok, StorageState::LowSpace}) { // 長く続く容量不足では、隠さない
        s.storage = storage;
        CHECK(MakeNotice(s) == expected);
    }
    s.list = s.filtered = true;
    expected.unfilter = true;
    CHECK(MakeNotice(s) == expected);
    s.list = false;

    // 対処が必要な知らせと、すぐに終わる知らせを先に出す
    for (const StorageState storage : {StorageState::SaveFailed, StorageState::CopyUnavailable}) {
        s.storage = storage;
        CHECK(!MakeNotice(s).dismiss);
    }
    s.storage = StorageState::Ok;
    s.folderError = LoadError::Unreachable;
    CHECK(MakeNotice(s).text == NoticeText::Reason && !MakeNotice(s).dismiss);
    s.folderError = LoadError::None;
    s.reloading = true;
    CHECK(MakeNotice(s).text == NoticeText::Reloading && !MakeNotice(s).dismiss);
    s.reloading = false;
    s.screen = Screen::Error;
    CHECK(!MakeNotice(s).dismiss);
}

TEST(NoticeForDeletion)
{
    const auto expected = [](NoticeText text, bool cancel) {
        Notice notice{text};
        notice.cancel = cancel;
        return notice;
    };
    NoticeState s;
    s.registered = true;
    for (const Screen screen : {Screen::Page, Screen::Error}) // すべて消すと、画像がないという画面になる
        for (const bool list : {false, true}) {
            s.screen = screen;
            s.list = list;
            s.deletion = DeletionState::Checking;
            CHECK(MakeNotice(s) == expected(NoticeText::MarksChecking, true));
            s.deletion = DeletionState::Running;
            CHECK(MakeNotice(s) == expected(NoticeText::Deleting, true));
            s.deletion = DeletionState::Stopping;
            CHECK(MakeNotice(s) == expected(NoticeText::DeleteStopping, false));
            s.deletion = DeletionState::Finished;
            CHECK(MakeNotice(s) == expected(NoticeText::DeleteFinished, false));
            s.deletion = DeletionState::LinkRefused;
            CHECK(MakeNotice(s) == expected(NoticeText::LinkRefused, false));
        }
    s.list = false;
    s.screen = Screen::Page;
    s.deletion = DeletionState::Asking;
    CHECK(MakeNotice(s).Empty());
    s.screen = Screen::Loading;
    s.deletion = DeletionState::Running;
    CHECK(MakeNotice(s).Empty()); // 「読み込み中」の中止と間違えないようにする
}

TEST(NoticeForCopies)
{
    NoticeState s;
    s.registered = s.fromCopy = true;
    s.screen = Screen::Page;
    CHECK(MakeNotice(s) == Notice{}); // すぐに終わる確認では、何も出さない
    s.checking = true;
    CHECK(MakeNotice(s) == Notice{NoticeText::Checking});
    s.folderError = LoadError::Unreachable;
    Notice failed{NoticeText::Reason, LoadError::Unreachable, false, true, false, false, true};
    CHECK(MakeNotice(s) == failed); // 理由と、複製を表示していること
    s = {};
    s.registered = s.reducedShown = true;
    s.screen = Screen::Page;
    CHECK(MakeNotice(s) == (Notice{NoticeText::Reduced, LoadError::None, false, true, false, false}));
}

TEST(NoticeForStorageComesLast)
{
    NoticeState s;
    s.registered = true;
    s.screen = Screen::Page;
    s.storage = StorageState::LowSpace;
    CHECK(MakeNotice(s) == Notice{NoticeText::LowSpace});
    s.storage = StorageState::CopyUnavailable;
    Notice unavailable{NoticeText::CopyUnavailable};
    unavailable.settings = true; // 保存先を変えられるようにする
    CHECK(MakeNotice(s) == unavailable);
    s.storage = StorageState::SaveFailed;
    s.list = true;
    CHECK(MakeNotice(s) == Notice{NoticeText::SaveFailed}); // 一覧でも出す
    s.signInNeeded = true;
    CHECK(MakeNotice(s).text == NoticeText::Reason); // 利用者が対処できるものを先に出す
}

TEST(NoticeExplainsLockedOrder)
{
    NoticeState state;
    state.list = state.orderLocked = state.signInNeeded = true;
    CHECK(MakeNotice(state) == Notice{NoticeText::OrderLocked}); // 今の操作への答えを、先に出す
    state.list = false;
    state.screen = Screen::Page;
    CHECK(MakeNotice(state).Empty());
}

TEST(PdfPagesAreComparedByNumber)
{
    const auto list = [](uint32_t pages, uint64_t bytes, bool image) {
        std::vector<PageInfo> result;
        if (image) result.push_back({"0.jpg", 1});
        for (uint32_t page = 1; page <= pages; ++page) result.push_back({"a.pdf", bytes, false, 5, false, page, pages});
        return result;
    };
    CHECK(CompareFolders(list(3, 10, false), list(3, 10, false)).same);
    const FolderDiff moved = CompareFolders(list(3, 10, false), list(3, 10, true));
    CHECK(!moved.same && moved.previous == (std::vector<size_t>{FolderDiff::kNone, 0, 1, 2}));
    const FolderDiff changed = CompareFolders(list(3, 10, false), list(4, 11, false));
    CHECK(changed.previous == std::vector<size_t>(4, FolderDiff::kNone));

    // 開けなかった PDF を開けるようになった
    auto broken = list(1, 10, false);
    broken[0].error = LoadError::InUse;
    CHECK(!CompareFolders(broken, list(1, 10, false)).same);
}
