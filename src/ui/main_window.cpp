#include "ui/main_window.h"

#include "core/amount_text.h"
#include "core/log_text.h"
#include "core/rating_csv.h"
#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/handles.h"
#include "platform/log.h"
#include "ui/confirm.h"
#include "ui/resource.h"
#include "ui/theme.h"

#include <dbt.h>
#include <shellapi.h>
#include <windowsx.h>

#include <commctrl.h>

#include <algorithm>
#include <atomic>
#include <numeric>
#include <set>
#include <thread>

namespace iv {

namespace {

constexpr UINT kLoadedMessage = WM_APP + 1; // 結果は PageLoader が持つので、引数は使わない
constexpr UINT kPreloadedMessage = WM_APP + 2; // 同じく Preloader が持つ
constexpr UINT kStateMessage = WM_APP + 3;     // 同じく StateStore が持つ
constexpr UINT kThumbnailMessage = WM_APP + 4; // 同じく ThumbnailCache が持つ
constexpr UINT kSignedInMessage = WM_APP + 5;  // 同じく SignInBox が持つ
constexpr UINT kCopiesMessage = WM_APP + 6;    // 同じく CopyStore が持つ
constexpr UINT kStartCheckedMessage = WM_APP + 7; // 同じく StartCheck が持つ
constexpr UINT kExportedMessage = WM_APP + 8;  // 同じく ExportBox が持つ
constexpr UINT kDeletionMessage = WM_APP + 9;  // 同じく DeletionJob が持つ
constexpr UINT kUpdateMessage = WM_APP + 10;  // 同じく UpdateBox が持つ
constexpr UINT_PTR kLoadingTimer = 1; // 間に合わなければ「読み込み中」を出す
constexpr UINT kLoadingDelayMs = 50; // タイマーの誤差と画面の更新を待つ時間を足しても、100 ms 以内に表示する
constexpr UINT_PTR kFullscreenTimer = 2; // 全画面で、バーと登録解除ボタンを出すか確かめる
constexpr UINT kFullscreenIntervalMs = 50; // 描く時間を足しても、100 ms 以内に出す
constexpr UINT_PTR kSettleTimer = 3; // めくりが止まったことを知る
constexpr UINT kSettleDelayMs = 200;
constexpr UINT_PTR kReplanTimer = 4; // 計画の作り直しを、100ms 分まとめる
constexpr UINT kReplanDelayMs = 100;
constexpr UINT_PTR kMemoryTimer = 5; // PC の空きメモリを確かめる
constexpr UINT kMemoryIntervalMs = 1000;
constexpr UINT_PTR kRecoverTimer = 6; // メモリの確保に失敗して途中で止まった処理を、やり直す
constexpr UINT kRecoverDelayMs = 100;
constexpr UINT_PTR kSaveTimer = 7; // 最後に見た位置を保存する
constexpr UINT_PTR kSlowTimer = 8;   // 応答がないことを知らせる
constexpr UINT_PTR kNoticeTimer = 9; // すぐに終わる再読み込みでは、帯を出さない
constexpr UINT kNoticeDelayMs = 100;
constexpr UINT kCheckingDelayMs = 500; // 複製を表示した後の確認。ふつうはすぐに終わるので、帯を点滅させない
constexpr int kUnknownReads = 1; // 保存場所を確かめるまでの、同時に読む数
constexpr std::chrono::milliseconds kExitSaveTimeout{800};
constexpr UINT_PTR kRetryTimer = 10; // フォルダーの自動再試行
constexpr UINT kRetryIntervalMs = 250;
constexpr UINT_PTR kCheckingTimer = 12; // 複製を表示した後の確認が、すぐには終わらない
constexpr UINT_PTR kPageRetryTimer = 11; // 表示中のページの自動再試行
constexpr UINT_PTR kViewTimer = 13; // 開いたフォルダーを「見た」と数えるまで
constexpr UINT_PTR kOrderLockedTimer = 14; // 並べ替えられない理由を消すまで
constexpr UINT kOrderLockedMs = 5000;
constexpr UINT_PTR kStartTimer = 15; // 前回の場所から応答がなければ、待たずに選択画面を開く
constexpr UINT kStartTimeoutMs = 500;
constexpr UINT_PTR kExportTimer = 16; // 「書き出し中」を出すまでと、終わった知らせを消すまで
constexpr UINT kExportedMs = 5000;
constexpr UINT_PTR kDeletionTimer = 17; // 削除の進み具合を示す間隔と、終わった知らせを消すまで
constexpr UINT kDeletionIntervalMs = 100, kDeletedMs = 5000, kDeletionTroubleMs = 30000; // 消せなかった理由は、長めに出す
constexpr UINT_PTR kOpeningTimer = 20; // 開いている間、進捗を更新する。1件ごとに描き直すと、多数を開くのが遅くなる
constexpr UINT_PTR kCompletionTimer = 21; // 終わった知らせを消すまで
constexpr UINT_PTR kProgressTimer = 19; // PDF を読んでいる間、割合を更新する
constexpr UINT kProgressMs = 200;
constexpr UINT_PTR kRatingTimer = 18; // 変えた評価を、画像の上に示しておく間
constexpr UINT kRatingShownMs = 1000;
constexpr std::chrono::hours kExpiryInterval{24}; // 期限の過ぎた履歴を消す間隔
constexpr std::chrono::minutes kLongestExpiryDelay{1}; // 先読みが落ち着かなくても、起動からこの時間で消す
constexpr int kCenteredNoticeOffset = 56; // 96 DPI 基準。画面の中央に出した文との間隔
constexpr uint64_t kBatchBit = 1ull << 63; // 一覧のフォルダーの番号と区別する
constexpr size_t kNearDistance = 2; // GPU へ転送しておく前後の枚数
constexpr DWORD kStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
constexpr SIZE kInitialSize{1024, 768}; // 96 DPI 基準
constexpr SIZE kMinimumSize{640, 360};

UINT ErrorText(LoadError error, bool page)
{
    switch (error) {
    case LoadError::Authentication: return IDS_ERROR_AUTHENTICATION;
    case LoadError::Unreachable: return IDS_ERROR_UNREACHABLE;
    case LoadError::DriveMissing: return IDS_ERROR_DRIVE_MISSING;
    case LoadError::Download: return IDS_ERROR_DOWNLOAD;
    case LoadError::AccessDenied: return IDS_ERROR_ACCESS_DENIED;
    case LoadError::NotFound: return page ? IDS_ERROR_FILE_NOT_FOUND : IDS_ERROR_FOLDER_NOT_FOUND;
    case LoadError::InUse: return IDS_ERROR_IN_USE;
    case LoadError::NotFolder: return IDS_ERROR_NOT_FOLDER;
    case LoadError::NoImages: return IDS_ERROR_NO_IMAGES;
    case LoadError::BadImage: return IDS_ERROR_BAD_IMAGE;
    case LoadError::BadPdf: return IDS_ERROR_BAD_PDF;
    case LoadError::PasswordNeeded: return IDS_ERROR_PASSWORD;
    case LoadError::TooLarge: return IDS_ERROR_TOO_LARGE;
    case LoadError::OutOfMemory: return IDS_ERROR_OUT_OF_MEMORY;
    case LoadError::Cancelled: return IDS_ERROR_CANCELLED;
    case LoadError::NotRecycled: return IDS_REASON_NOT_RECYCLED;
    default: return IDS_ERROR_READ_FAILED;
    }
}

// 削除できなかった理由。区別しなくてよいものは空
std::wstring DeletionReason(LoadError error)
{
    if (error == LoadError::InUse) return LoadText(IDS_REASON_IN_USE);
    if (error == LoadError::AccessDenied) return LoadText(IDS_REASON_ACCESS_DENIED);
    if (error == LoadError::NotRecycled) return LoadText(IDS_REASON_NOT_RECYCLED);
    return IsConnectionError(error) ? LoadText(IDS_REASON_UNREACHABLE) : std::wstring();
}

std::wstring CountText(UINT text, size_t count, LoadError error = LoadError::None)
{
    const std::wstring line = FormatText(text, {ToWide(FormatCount(count))}), reason = DeletionReason(error);
    return reason.empty() ? line : FormatText(IDS_WITH_REASON, {line, reason});
}

bool AskToDelete(HWND owner, const DeletionSummary& summary)
{
    std::wstring detail = summary.permanent == 0  ? LoadText(IDS_DELETE_CONFIRM_RECYCLE)
                          : summary.recycled == 0 ? LoadText(IDS_DELETE_CONFIRM_PERMANENT)
                                                  : FormatText(IDS_DELETE_CONFIRM_MIXED, {ToWide(FormatCount(summary.recycled)), ToWide(FormatCount(summary.permanent))});
    if (summary.cloud) detail += L"\n" + LoadText(IDS_DELETE_CONFIRM_CLOUD);
    if (summary.changed) detail += L"\n\n" + CountText(IDS_DELETE_CONFIRM_CHANGED, summary.changed);
    if (summary.unreachable) detail += L"\n\n" + CountText(IDS_DELETE_CONFIRM_UNREACHABLE, summary.unreachable);
    return Confirm(owner, LoadText(IDS_APP_NAME), FormatText(IDS_DELETE_CONFIRM, {ToWide(FormatCount(summary.Count())), ToWide(FormatBytes(summary.bytes))}), detail,
                   LoadText(IDS_DELETE_CONFIRM_DELETE));
}

constexpr uint32_t ToRgb(COLORREF color) { return uint32_t{GetRValue(color)} << 16 | uint32_t{GetGValue(color)} << 8 | GetBValue(color); }

// 画面を出している間だけ、true にする
class FlagScope {
public:
    explicit FlagScope(bool& flag) : flag_(flag) { flag_ = true; }
    ~FlagScope() { flag_ = false; }
    FlagScope(const FlagScope&) = delete;
    FlagScope& operator=(const FlagScope&) = delete;

private:
    bool& flag_;
};

struct MenuItem {
    int command; // 0 なら区切り線
    UINT text = 0;
    bool enabled = true;
};

UniqueMenu MakeMenu(std::initializer_list<MenuItem> items)
{
    UniqueMenu menu(CreatePopupMenu());
    for (const MenuItem& item : items) {
        const BOOL added = item.command ? AppendMenuW(menu.Get(), item.enabled ? MF_STRING : MF_STRING | MF_GRAYED, static_cast<UINT_PTR>(item.command), LoadText(item.text).c_str())
                                        : AppendMenuW(menu.Get(), MF_SEPARATOR, 0, nullptr);
        if (!added) {
            LogFailure("AppendMenuW", GetLastError());
            return {};
        }
    }
    return menu;
}

// position の前に、子のメニューを入れる
void InsertSubmenu(const UniqueMenu& menu, UINT position, UniqueMenu child, UINT text, bool enabled = true)
{
    if (!menu || !child) return;
    if (InsertMenuW(menu.Get(), position, MF_BYPOSITION | MF_POPUP | (enabled ? 0u : MF_GRAYED), reinterpret_cast<UINT_PTR>(child.Get()), LoadText(text).c_str()))
        static_cast<void>(child.Release()); // 親のメニューと一緒に破棄される
    else
        LogFailure("InsertMenuW", GetLastError());
}

// ワーカースレッドから、結果があることだけを知らせる。
// フォルダーを読んだ結果を、ログに残す。
void LogFolder(const char* action, const LoadedFolder& folder)
{
    const std::string result = folder.error != LoadError::None ? ErrorName(folder.error) : folder.pages ? std::to_string(folder.pages->size()) + " images" : "no images of its own";
    LogEvent(std::string("folder ") + action + ": " + result + " " + ToUtf8(folder.path));
}

std::function<void()> Notifier(HWND window, UINT message)
{
    return [=] {
        if (!PostMessageW(window, message, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 結果は送り手に残る
    };
}

} // namespace

struct MainWindow::SignInBox {
    std::mutex mutex;
    std::optional<SignInResult> result;
};

struct MainWindow::ExportBox {
    std::mutex mutex;
    std::optional<std::pair<uint64_t, DWORD>> result; // 番号と、エラーコード
};

struct MainWindow::UpdateBox {
    std::mutex mutex;
    std::optional<std::optional<AppVersion>> found; // 確かめ終えたら入る。中が空なら、分からなかった
    std::optional<bool> opened;
};

// 1回の削除。ワーカーは finished を true にするまで、UI は次の仕事を渡すまで、ほかの項目に触れる
struct MainWindow::DeletionJob {
    std::vector<std::string> paths; // フォルダー。plans、results と同じ順
    std::vector<std::vector<FileMark>> marks;
    std::vector<DeletionPlan> plans;
    std::vector<DeletionResult> results;
    size_t total = 0;
    bool aborted = false; // メモリの不足などで、続けられなかった
    std::atomic<size_t> done = 0;
    std::atomic<bool> finished = false;

    // 裏で work を行い、終わったら owner に知らせる
    static void Start(GroupRunner& runner, uint64_t serial, HWND owner, const std::shared_ptr<DeletionJob>& job, std::function<void(DeletionJob&, const std::stop_token&)> work)
    {
        job->finished = false;
        // 応答しない保存場所で止まった前の仕事を待たないよう、組を分ける
        runner.Submit({3, L"delete" + std::to_wstring(serial), true, [job, owner, work = std::move(work)](const std::stop_token& stop) {
            try {
                work(*job, stop);
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0);
                job->aborted = true;
            }
            job->finished = true;
            if (!PostMessageW(owner, kDeletionMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 終了した
        }});
    }
};

struct MainWindow::StartCheck {
    std::wstring folder;
    std::atomic<bool> done = false, exists = false; // done を最後に書く
};

std::optional<POINT> CursorOver(HWND window)
{
    POINT cursor{};
    if (!GetCursorPos(&cursor) || GetAncestor(WindowFromPoint(cursor), GA_ROOT) != window) return std::nullopt;
    return cursor;
}

MainWindow::MainWindow(const Options& options)
    : library_(PathKey, CompareNatural), saveDelay_(options.saveDelay), signInBox_(std::make_shared<SignInBox>()),
      signIn_(options.signIn), defaultMemory_(options.memoryLimit ? options.memoryLimit : DefaultMemoryLimit(GetMemoryStatus().installed)),
      defaultCopyFolder_(options.copies.folder), completedTime_(options.completedTime), troubleTime_(options.troubleTime), editSettings_(options.editSettings), pickFolders_(options.pickFolders), folderExists_(options.folderExists), now_(options.now), monitorSizes_(options.monitorSizes), markFullscreen_(options.markFullscreen), taskbarCreated_(RegisterWindowMessageW(L"TaskbarCreated")), cursor_(options.cursor), viewDelay_(options.viewDelay), confirmExit_(options.confirmExit), showHistory_(options.showHistory), confirmClear_(options.confirmClear), confirmClearCopies_(options.confirmClearCopies), confirmRemove_(options.confirmRemove), confirmReset_(options.confirmReset), chooseRatings_(options.chooseRatings), chooseFilter_(options.chooseFilter), exportBox_(std::make_shared<ExportBox>()), pickCsvFile_(options.pickCsvFile), exportFile_(options.exportFile), confirmDelete_(options.confirmDelete), confirmClearMarks_(options.confirmClearMarks), planDeletion_(options.planDeletion), deleteFiles_(options.deleteFiles), updateBox_(std::make_shared<UpdateBox>()), versionText_(options.version), findVersion_(options.findVersion), openUpdate_(options.openUpdate), slowDelay_(options.slowDelay),
      budget_(defaultMemory_, options.restoreDelay)
{
    const UINT dpi = GetDpiForSystem();
    Create(L"ImageViewerMain", LoadText(IDS_APP_NAME).c_str(), kStyle, WS_EX_CONTROLPARENT, nullptr,
           ScaleForDpi(kInitialSize.cx, dpi), ScaleForDpi(kInitialSize.cy, dpi));
    view_ = std::make_unique<ImageView>(hwnd_);
    edge_ = std::make_unique<EdgeButton>(hwnd_, IDC_UNREGISTER);
    bar_ = std::make_unique<BottomBar>(hwnd_);
    notice_ = std::make_unique<NoticeBar>(hwnd_);
    if (!options.copies.folder.empty()) {
        CopyStore::Options copies = options.copies;
        copies.waitForSettings = !options.stateFolder.empty(); // 保存先などが分かるまで、書き始めない
        copies_ = std::make_unique<CopyStore>(std::move(copies), Notifier(hwnd_, kCopiesMessage));
    }
    PageLoader::LoadImageFunction loadImage = LoadImageFile;
    PageLoader::LoadPdfFunction loadPdf = LoadPdf;
    PageLoader::ReadFolderFunction readFolder = options.readFolder ? options.readFolder : copies_ ? copies_->FolderReader() : ReadFolder;
    loader_ = std::make_unique<PageLoader>(Notifier(hwnd_, kLoadedMessage), copies_ ? copies_->Connect(loadImage) : loadImage, std::move(readFolder),
                                           copies_ ? copies_->Connect(loadPdf) : loadPdf);
    preloader_ = std::make_unique<Preloader>(Notifier(hwnd_, kPreloadedMessage), copies_ ? copies_->Connect(options.pageFunctions) : options.pageFunctions,
                                             options.decodeThreads);
    thumbnails_ = std::make_unique<ThumbnailCache>(Notifier(hwnd_, kThumbnailMessage), ToRgb(kDarkBackground));
    // 一覧の操作の途中で例外を通り抜けさせない。
    const auto guarded = [this](auto action) {
        return [this, action](auto... arguments) {
            try {
                action(arguments...);
            } catch (const std::bad_alloc&) {
                OnOutOfMemory();
            }
        };
    };
    tiles_ = std::make_unique<FolderTiles>(hwnd_, FolderTiles::Handler{
        [this](size_t index) { return DescribeTile(index); },
        guarded([this](size_t index) { ShowFolder(index); }),
        guarded([this](const std::vector<size_t>& indices) { RemoveSelected(indices); }),
        guarded([this](size_t index) {
            if (library_.At(index).status == FolderStatus::Reading) StopReading(index);
            else Check(index, true, true);
            UpdateNotice();
        }),
        [this](const std::vector<size_t>& indices, size_t before) { return MoveTiles(indices, before); },
        guarded([this] {
            UpdateThumbnails();
            Replan();
        }),
        [this](size_t index) { return TileTip(index); },
        [this] {
            try {
                return CanMoveTiles();
            } catch (const std::bad_alloc&) {
                OnOutOfMemory();
                return false;
            }
        },
        [this](size_t index) { return library_.At(index).id; },
    });
    view_->SetZoomObserver([this] {
        const Zoom& zoom = view_->ZoomState();
        const bool image = !listMode_ && state_.CurrentScreen() == Screen::Page;
        bar_->SetZoom(zoom.Percent(), image && zoom.CanZoomIn(), image && zoom.CanZoomOut());
        RequestDetail();
    });
    SetTimer(hwnd_, kMemoryTimer, kMemoryIntervalMs, nullptr);
    DragAcceptFiles(hwnd_, TRUE);
    Layout();
    ShowState();
    UpdateBar();
    SetFocus(Content());
    if (!options.stateFolder.empty()) store_ = std::make_unique<StateStore>(options.stateFolder, Notifier(hwnd_, kStateMessage));
    if (findVersion_) {
        update_.status = UpdateStatus::Unknown;
        CheckUpdate();
    }
}

MainWindow::~MainWindow() = default;

std::optional<LRESULT> MainWindow::OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    try {
        return HandleMessage(message, wParam, lParam);
    } catch (const std::bad_alloc&) {
        OnOutOfMemory();
        return 0;
    }
}

// メッセージループから直接呼ばれるので、例外を外へ出すとアプリが終了する。
bool MainWindow::PreTranslate(const MSG& message)
{
    try {
        return HandleKey(message);
    } catch (const std::bad_alloc&) {
        OnOutOfMemory();
    } catch (const std::exception& e) {
        LogFailure(e.what(), 0);
    }
    return true;
}

void MainWindow::OnOutOfMemory() noexcept
{
    LogFailure("MainWindow: out of memory", ERROR_NOT_ENOUGH_MEMORY);
    budget_.ReduceAfterFailure();
    SetTimer(hwnd_, kRecoverTimer, kRecoverDelayMs, nullptr);
}

// どこで止まったかによらず、今の状態に画面と計画を合わせ直す。再び失敗したら、OnOutOfMemory が次の機会を作る。
void MainWindow::Recover()
{
    UpdateBar();
    OnLoaded();
    for (size_t i = 0; copies_ && i < library_.Count(); ++i) ShowCopy(i); // 記録を受け取る途中で止まった分
    StartChecks();
    UpdateNotice();
    if (listMode_) {
        const size_t shown = CurrentIndex().value_or(tiles_->Selected());
        const uint64_t selected = shown < library_.Count() ? library_.At(shown).id : 0;
        ArrangeFolders(); // 並べ替えの途中で止まった分
        RefreshTiles(TileOf(selected), true);
        Replan();
        return;
    }
    const std::optional<size_t> index = CurrentIndex();
    if (index) {
        const FolderEntry& entry = library_.At(*index);
        if (state_.Folder() != entry.path || (entry.status == FolderStatus::Ready) != (state_.Pages() != nullptr)) {
            ApplyFolder();
            return;
        }
    }
    if (!state_.Pages()) {
        if (state_.CurrentScreen() != Screen::Loading) ShowState();
        Replan();
        return;
    }
    OnPreloaded();
    if (state_.CurrentScreen() == Screen::Loading) {
        StartPage();
    } else {
        if (state_.CurrentScreen() == Screen::Page) ShowPage();
        else ShowState();
        Replan();
    }
    RequestDetail();
}

std::optional<LRESULT> MainWindow::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case kLoadedMessage: OnLoaded(); return 0;
    case kPreloadedMessage: OnPreloaded(); return 0;
    case kStateMessage: OnStateLoaded(); return 0;
    case kThumbnailMessage: OnThumbnails(); return 0;
    case kSignedInMessage: OnSignedIn(); return 0;
    case kExportedMessage: OnExported(); return 0;
    case kDeletionMessage: OnDeletion(); return 0;
    case kUpdateMessage: OnUpdate(); return 0;
    case kCopiesMessage: OnCopies(); return 0;
    case kStartCheckedMessage: FinishStartCheck(false); return 0;
    case WM_CLOSE:
        if (!closing_ && (editing_ || !ConfirmExit())) return 0; // 開いている画面を、先に閉じてもらう
        return std::nullopt;
    case WM_DEVICECHANGE: OnDeviceChange(wParam, lParam); return TRUE;
    case WM_COMMAND: OnCommand(LOWORD(wParam)); return 0;
    case WM_CONTEXTMENU: OnContextMenu(reinterpret_cast<HWND>(wParam), lParam); return 0;
    case WM_TIMER: OnTimer(wParam); return 0;
    case WM_DROPFILES: OnDrop(wParam); return 0;
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED || !bar_) return 0;
        Layout();
        if (!sizing_) OnAreaChanged();
        return 0;
    case WM_ENTERSIZEMOVE: sizing_ = true; return 0;
    case WM_EXITSIZEMOVE:
        sizing_ = false;
        OnAreaChanged();
        return 0;
    case WM_MOUSEWHEEL: { // 子ウィンドウが処理しなかったものが届く
        if ((GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) == 0 || !view_ || listMode_) return std::nullopt;
        wheel_ += GET_WHEEL_DELTA_WPARAM(wParam);
        const int steps = wheel_ / WHEEL_DELTA;
        wheel_ %= WHEEL_DELTA;
        POINT at{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(view_->Handle(), &at);
        if (steps != 0) view_->ZoomBy(steps, Point{double(at.x), double(at.y)});
        return 0;
    }
    case WM_SETFOCUS:
        if (tiles_) SetFocus(Content());
        return 0;
    case WM_GETMINMAXINFO: {
        const UINT dpi = GetDpiForWindow(hwnd_);
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = {ScaleForDpi(kMinimumSize.cx, dpi), ScaleForDpi(kMinimumSize.cy, dpi)};
        return 0;
    }
    case WM_DPICHANGED: OnDpiChanged(*reinterpret_cast<const RECT*>(lParam)); return 0;
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        if (bar_) bar_->Rebuild();
        if (notice_) notice_->Rebuild();
        if (edge_) edge_->Rebuild();
        if (tiles_) tiles_->Rebuild();
        if (view_) InvalidateRect(view_->Handle(), nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND: return 1; // 子ウィンドウが全体を覆う
    case WM_ENDSESSION: // Windows の終了か、更新での入れ替え。この後すぐに止められるので、ここで書き終える
        if (wParam) {
            LogEvent("the session is ending");
            RememberPosition();
            SaveState();
            store_.reset();
            if (lParam & ENDSESSION_CLOSEAPP) { // 入れ替えでは、画面を開いていても、尋ねずに終わる
                closing_ = true;
                if (!PostMessageW(hwnd_, WM_CLOSE, 0, 0)) LogFailure("PostMessageW", GetLastError());
            }
        }
        return 0;
    case WM_DESTROY:
        RememberPosition();
        SaveState();
        // 応答しない保存場所があっても、それぞれ1秒以内に終わる。
        if (preloader_) preloader_->Clear();
        copies_.reset();
        loader_.reset();
        PostQuitMessage(0);
        return 0;
    default:
        if (taskbarCreated_ && message == taskbarCreated_ && beforeFullscreen_) markFullscreen_(hwnd_, true); // エクスプローラーが再起動した
        return std::nullopt;
    }
}

bool MainWindow::HandleKey(const MSG& message)
{
    if (message.hwnd != hwnd_ && !IsChild(hwnd_, message.hwnd)) return false;
    if (message.message == WM_SYSKEYDOWN && listMode_ && !bar_->HasFocus() && message.wParam >= VK_LEFT && message.wParam <= VK_DOWN) {
        tiles_->MoveSelected(message.wParam); // Alt+矢印。VK_LEFT、VK_UP、VK_RIGHT、VK_DOWN は連番
        return true;
    }
    if (message.message != WM_KEYDOWN) return false;
    if (message.wParam == VK_F5 && GetKeyState(VK_MENU) >= 0) {
        if ((message.lParam & (1 << 30)) != 0) return true;
        if (GetKeyState(VK_CONTROL) < 0) ReloadAll();
        else Reload();
        return true;
    }
    if (message.wParam == VK_OEM_COMMA && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0) {
        if ((message.lParam & (1 << 30)) == 0) OpenSettings();
        return true;
    }
    if (message.wParam == 'H' && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0) {
        if ((message.lParam & (1 << 30)) == 0) OpenHistory();
        return true;
    }
    if (message.wParam == 'F' && listMode_ && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0) {
        if ((message.lParam & (1 << 30)) == 0) ChooseFilter();
        return true;
    }
    if (GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0) return false;
    const bool repeated = (message.lParam & (1 << 30)) != 0;
    for (const WPARAM zero : {WPARAM{'0'}, WPARAM{VK_NUMPAD0}}) {
        if (message.wParam < zero || message.wParam > zero + kMaxRating || GetKeyState(VK_SHIFT) < 0) continue;
        if (!repeated) Rate(static_cast<int>(message.wParam - zero));
        return true;
    }
    switch (message.wParam) {
    case VK_F11:
        if (!repeated) SetFullscreen(!beforeFullscreen_);
        return true;
    case VK_ESCAPE:
        if (tiles_->CancelDrag()) return true;
        if (repeated) return true; // 押し続けても、1つずつしか戻らない
        if (beforeFullscreen_) {
            SetFocus(Content());
            SetFullscreen(false);
        } else if (bar_->HasFocus() || notice_->HasFocus()) {
            SetFocus(Content());
        } else {
            ShowList();
        }
        return true;
    case VK_TAB:
        if (bar_->HasFocus()) {
            SetFocus(Content());
        } else if (notice_->Visible() && notice_->FocusNext()) {
            return true; // 帯のボタンを順に通ってから、下部バーへ移る
        } else {
            if (beforeFullscreen_) {
                barVisible_ = true;
                Layout();
            }
            bar_->TakeFocus();
        }
        return true;
    default: break;
    }
    if (notice_->HasFocus()) {
        if (message.wParam != VK_RETURN) return false;
        notice_->PressFocused();
        return true;
    }
    if (bar_->HasFocus() || listMode_) return false; // 矢印と Enter は、標準のツールバーとリストが処理する
    switch (message.wParam) {
    case VK_LEFT: AfterMove(state_.MoveBy(-1)); return true;
    case VK_RIGHT: AfterMove(state_.MoveBy(1)); return true;
    case VK_UP: MoveFolder(-1); return true;
    case VK_DOWN: MoveFolder(1); return true;
    case VK_HOME: AfterMove(state_.MoveToFirst()); return true;
    case VK_END: AfterMove(state_.MoveToLast()); return true;
    case VK_PRIOR:
    case VK_NEXT:
        if (const std::optional<size_t> index = CurrentIndex(); index && !repeated && GetKeyState(VK_SHIFT) >= 0) // 押し続けて、何周もしないようにする
            Rate(StepRating(records_.Rating(library_.At(*index).key), message.wParam == VK_PRIOR ? 1 : -1));
        return true;
    case VK_DELETE:
        if (!repeated && GetKeyState(VK_SHIFT) >= 0) ToggleMark(); // Shift+Delete は、ほかのアプリでは完全な削除なので使わない
        return true;
    default: return false;
    }
}

void MainWindow::OnCommand(int command)
{
    if (command >= IDC_RATE_NONE && command <= IDC_RATE_5) {
        Rate(command - IDC_RATE_NONE);
        return;
    }
    switch (command) {
    case IDC_OPEN: ChooseFolder(); break;
    case IDC_LIST: ShowList(); break;
    case IDC_PREVIOUS: AfterMove(state_.MoveBy(-1)); break;
    case IDC_NEXT: AfterMove(state_.MoveBy(1)); break;
    case IDC_FIRST: AfterMove(state_.MoveToFirst()); break;
    case IDC_LAST: AfterMove(state_.MoveToLast()); break;
    case IDC_PREVIOUS_FOLDER: MoveFolder(-1); break;
    case IDC_NEXT_FOLDER: MoveFolder(1); break;
    case IDC_STRETCH: ToggleStretch(); break;
    case IDC_OPEN_TILE:
        if (listMode_ && library_.Shown() > 0) ShowFolder(tiles_->Selected());
        break;
    case IDC_FILTER: ChooseFilter(); break;
    case IDC_CLEAR_FILTER: SetFilter({}); SetFocus(Content()); break;
    case IDC_ADD_RATED: AddRated(); break;
    case IDC_EXPORT_RATINGS: ExportRatings(); break;
    case IDC_RESET_TILES:
        if (listMode_ && library_.Shown() > 0) ResetPositions(tiles_->SelectedAll());
        break;
    case IDC_RESET_ALL: ResetAllPositions(); break;
    case IDC_MARK: ToggleMark(); break;
    case IDC_DELETE_MARKED: DeleteMarked(); break;
    case IDC_CLEAR_MARKS: ClearMarks(); break;
    case IDC_REMOVE_TILES:
        if (listMode_) RemoveSelected(tiles_->SelectedAll());
        break;
    case IDC_UNREGISTER: RemoveViewing(); break;
    case IDC_FULLSCREEN: SetFullscreen(!beforeFullscreen_); break;
    case IDC_ZOOM_IN: view_->ZoomBy(1); break;
    case IDC_ZOOM_OUT: view_->ZoomBy(-1); break;
    case IDC_RELOAD_ALL: ReloadAll(); break;
    case IDC_HISTORY: OpenHistory(); break;
    case IDC_ORDER: ShowOrderMenu(); break;
    case IDC_ORDER_MANUAL: SetOrder(FolderOrder::Manual); break;
    case IDC_ORDER_NEWEST: SetOrder(FolderOrder::Newest); break;
    case IDC_ORDER_OLDEST: SetOrder(FolderOrder::Oldest); break;
    case IDC_SETTINGS:
        OpenSettings();
        if (hwnd_ && notice_->HasFocus()) SetFocus(Content()); // 帯のボタンは、この後で消える
        break;
    // 帯のボタンは押すと消えることがあるので、操作の対象に戻す
    case IDC_RELOAD: Reload(); SetFocus(Content()); break;
    case IDC_SIGN_IN: StartSignIn(); SetFocus(Content()); break;
    case IDC_RELOAD_LISTED: ReloadListed(); SetFocus(Content()); break;
    case IDC_DISMISS:
        listed_.clear();
        UpdateNotice();
        SetFocus(Content());
        break;
    case IDC_UPDATE_START: StartUpdate(); SetFocus(Content()); break;
    case IDC_UPDATE_LATER:
        update_.postponed = true;
        UpdateNotice();
        SetFocus(Content());
        break;
    case IDC_CANCEL_LOADING:
        if (shownNotice_ == NoticeText::MarksChecking || shownNotice_ == NoticeText::Deleting) CancelDeletion();
        else if (shownNotice_ == NoticeText::Exporting) EndExport(ExportState::None);
        else if (shownNotice_ == NoticeText::Opening) {
            CancelOpening();
            UpdateNotice();
        }
        else CancelLoading();
        SetFocus(Content());
        break;
    default: break;
    }
}

void MainWindow::ChooseFolder()
{
    if (editing_ || startCheck_) return;
    if (settings_.openFolder.empty()) {
        PickAndOpen({});
        return;
    }
    // 切断中の NAS などは応答に時間がかかるので、裏で確かめる
    const auto check = std::make_shared<StartCheck>();
    check->folder = ToWide(settings_.openFolder);
    try {
        std::thread([check, exists = folderExists_, notify = Notifier(hwnd_, kStartCheckedMessage)] {
            try {
                check->exists = exists(check->folder);
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0);
            }
            check->done = true;
            notify();
        }).detach();
    } catch (const std::system_error&) {
        LogFailure("std::thread", GetLastError());
        PickAndOpen({});
        return;
    }
    startCheck_ = check;
    if (!SetTimer(hwnd_, kStartTimer, kStartTimeoutMs, nullptr)) FinishStartCheck(true);
}

void MainWindow::FinishStartCheck(bool timedOut)
{
    if (!startCheck_ || (!timedOut && !startCheck_->done)) return; // 後者は、前に待つのをやめた分の知らせ
    KillTimer(hwnd_, kStartTimer);
    const std::shared_ptr<StartCheck> check = std::move(startCheck_);
    if (!editing_) PickAndOpen(check->done && check->exists ? check->folder : std::wstring()); // 待つ間に、ほかの画面を開いていなければ
}

void MainWindow::PickAndOpen(const std::wstring& start)
{
    std::vector<std::wstring> paths;
    {
        const FlagScope picking(editing_);
        paths = pickFolders_(hwnd_, start);
    }
    if (paths.empty() || !hwnd_) return;
    const std::string next = NextOpenFolder(ToUtf8(paths.front()));
    if ((!store_ || stateLoaded_) && next != settings_.openFolder) { // 前の設定を読み終えていなければ、上書きしない
        settings_.openFolder = next;
        if (store_) store_->SaveSettings(settings_);
    }
    OpenTogether(std::move(paths));
}

// 一度に選んだものを、名前の自然順で開く。
void MainWindow::OpenTogether(std::vector<std::wstring> paths)
{
    std::ranges::sort(paths, [](const std::wstring& a, const std::wstring& b) { return CompareNatural(ToUtf8(a), ToUtf8(b)) < 0; });
    if (!paths.empty()) OpenFolders(std::move(paths));
}

std::wstring MainWindow::CopyFolder() const { return settings_.copyFolder.empty() ? defaultCopyFolder_ : ToWide(settings_.copyFolder); }

void MainWindow::OpenSettings()
{
    if (editing_ || (store_ && !stateLoaded_)) return; // 前の設定を、まだ読んでいない
    SettingsContext context{settings_, MemoryMbRange(GetMemoryStatus().installed), defaultMemory_ >> 20,
        [this] { return PreloadUsage{preloader_ ? preloader_->UsedBytes() : 0, budget_.Limit()}; }, defaultCopyFolder_, {}};
    for (size_t i = 0; i < library_.Count(); ++i) context.opened.push_back(library_.At(i).key);
    context.monitors = monitorSizes_();
    if (copies_) {
        context.copiesUsed = [this] { return copies_ ? copies_->Used() : CopyStore::Storage{}; }; // 画面を出している間に終了すると、なくなる
        context.clearCopies = [this] { if (copies_) copies_->Clear(); };
        context.cancelClearing = [this] { if (copies_) copies_->CancelClear(); };
        context.unreachable = [this] {
            size_t count = 0;
            for (size_t i = 0; copies_ && i < library_.Count(); ++i) count += library_.At(i).error != LoadError::None && copies_->HasCopies(library_.At(i).path);
            return count;
        };
        context.confirmClearCopies = confirmClearCopies_;
    }
    context.version = versionText_;
    context.update = [this] { return update_; };
    context.checkUpdate = [this] { CheckUpdate(); };
    context.startUpdate = [this] { StartUpdate(); };
    std::optional<Settings> edited;
    {
        const FlagScope editing(editing_);
        edited = editSettings_(hwnd_, context);
    }
    if (!edited || !hwnd_) return; // 後者は、画面を出している間に終了した

    const std::wstring before = CopyFolder();
    std::vector<std::string> old = std::move(settings_.oldFolders); // 画面を出している間に、減っていることがある
    settings_ = std::move(*edited);
    const std::string key = PathKey(ToUtf8(CopyFolder()));
    std::erase_if(old, [&key](const std::string& folder) { return PathKey(folder) == key; });
    if (copies_ && PathKey(ToUtf8(before)) != key) old.push_back(ToUtf8(before));
    settings_.oldFolders = std::move(old);
    LogEvent("settings changed: " + OneLine(FormatSettings(settings_)));
    if (store_) store_->SaveSettings(settings_);
    ExpireHistory(); // 保存日数を短くしたとき
    UseSettings();
    Replan();
    UpdateNotice();
}

// 今の設定を、先読みと複製に伝える。
void MainWindow::UseSettings()
{
    const Range range = MemoryMbRange(GetMemoryStatus().installed);
    budget_.SetLimit(settings_.memoryMb ? std::clamp(settings_.memoryMb, range.min, range.max) << 20 : defaultMemory_);
    if (!copies_) return;
    CopyStore::Settings copies{CopyFolder(), settings_.copy, settings_.copyGb << 30, std::chrono::hours(24 * settings_.copyDays), settings_.shrink, {}, ShrinkArea(settings_), settings_.keepRating};
    for (const std::string& folder : settings_.oldFolders) copies.oldFolders.push_back(ToWide(folder));
    copies_->Configure(std::move(copies));
}

void MainWindow::OnDrop(WPARAM wParam)
{
    struct Finish {
        HDROP drop;
        ~Finish() { DragFinish(drop); }
    } const files{reinterpret_cast<HDROP>(wParam)};
    std::vector<std::wstring> paths(DragQueryFileW(files.drop, 0xFFFFFFFF, nullptr, 0));
    for (UINT i = 0; i < paths.size(); ++i) {
        paths[i].resize(DragQueryFileW(files.drop, i, nullptr, 0));
        if (DragQueryFileW(files.drop, i, paths[i].data(), static_cast<UINT>(paths[i].size() + 1)) == 0) paths[i].clear();
    }
    std::erase_if(paths, [](const std::wstring& path) { return path.empty(); });
    OpenTogether(std::move(paths));
}

void MainWindow::OpenFolders(std::vector<std::wstring> paths)
{
    std::set<std::string> given; // 2度渡したものは、1件と数える
    std::vector<std::wstring> repeated;
    repeated.swap(paths);
    for (std::wstring& path : repeated)
        if (given.insert(PathKey(ToUtf8(path))).second) paths.push_back(std::move(path));
    if (paths.empty()) return;
    ClearCompletion();
    RememberPosition();
    EndView();
    current_ = 0;
    pageRequest_ = detailRequest_ = 0;
    openRequest_ = state_.BeginOpen(ToUtf8(paths.front()));
    SetListMode(false);
    ResetWaiting();
    SetWindowTextW(hwnd_, (FolderName(paths.front()) + L" - " + LoadText(IDS_APP_NAME)).c_str());
    ShowPageSoon();
    UpdateBar();

    const uint64_t id = ++lastBatch_ | kBatchBit;
    const OpenTally tally(paths.size());
    batches_.push_back({id, {}, {std::make_move_iterator(paths.begin()), std::make_move_iterator(paths.end())}, LoadError::None, {}, {}, tally});
    showing_ = id;
    OpenNext(id);
    UpdateNotice();
}

// まとめて開いたフォルダーの、次の1件を読む。1件ずつ読むので、渡した順に並ぶ。
void MainWindow::OpenNext(uint64_t batch)
{
    const auto it = std::ranges::find(batches_, batch, &Batch::id);
    if (it == batches_.end()) return;
    while (!it->rest.empty()) {
        const std::wstring path = std::move(it->rest.front());
        it->rest.pop_front();
        if (const std::optional<size_t> existing = library_.Find(ToUtf8(path))) {
            // 失敗していたものを表示するときは、自動で読み直すか、再読み込みのボタンが別に出る
            if (showing_ != batch || library_.At(*existing).error == LoadError::None) it->listed.push_back(library_.At(*existing).id);
            it->tally.Finish(OpenTally::Result::Listed);
            if (showing_ == batch) ShowFolder(*existing);
            continue;
        }
        if (const PageList copied = copies_ ? copies_->Listing(ToUtf8(path)) : nullptr; copied && !copied->empty()) { // 前に複製したフォルダー。先に表示し、裏で確かめる
            const size_t index = AddFolder(ToUtf8(path));
            it->added.push_back(library_.At(index).id);
            it->tally.Finish(OpenTally::Result::Added);
            ShowCopy(index);
            if (listMode_) RefreshTiles(tiles_->Selected(), true);
            if (showing_ == batch) ShowFolder(index, false);
            Check(index, true, false);
            SaveState();
            continue;
        }
        try {
            it->current = path;
            loader_->OpenFolder(batch, path, {true, true});
            return;
        } catch (const std::exception& e) { // メモリかスレッドが足りない
            LogFailure(e.what(), 0);
            it->error = LoadError::OutOfMemory;
            it->tally.Finish(OpenTally::Result::Failed);
        }
    }
    const LoadError error = it->error;
    AnnounceListed(*it);
    if (it->tally.Several()) {
        opened_.loaded += it->tally.Added();
        opened_.failed += it->tally.Failed();
    }
    batches_.erase(it);
    FinishOpening();
    if (showing_ != batch) return;
    showing_ = 0;
    state_.FinishOpen(openRequest_, error, nullptr);
    ShowState();
}

// 開いている途中の、複数のフォルダーの進み具合。なければ total は 0
OpenTally::Progress MainWindow::Opening() const
{
    OpenTally::Progress sum;
    for (const Batch& batch : batches_) {
        if (!batch.tally.Several()) continue;
        sum.done += batch.tally.Shown().done;
        sum.total += batch.tally.Shown().total;
    }
    return sum;
}

// まとめて開いたものが、すべて終わっていれば知らせる
void MainWindow::FinishOpening()
{
    if (std::ranges::any_of(batches_, [](const Batch& batch) { return batch.tally.Several(); })) return;
    const Completion opened = std::exchange(opened_, {});
    if (opened.loaded + opened.failed > 0) Complete(opened.loaded, opened.failed, false);
}

void MainWindow::Complete(size_t loaded, size_t failed, bool reloaded)
{
    ClearCompletion();
    const std::chrono::milliseconds time = failed > 0 ? troubleTime_ : completedTime_;
    if (time.count() > 0 && SetTimer(hwnd_, kCompletionTimer, static_cast<UINT>(time.count()), nullptr) != 0) completion_ = {loaded, failed, reloaded};
}

void MainWindow::ClearCompletion()
{
    if (completion_) KillTimer(hwnd_, kCompletionTimer);
    completion_.reset();
}

std::wstring MainWindow::CompletionText() const
{
    const std::wstring loaded = std::to_wstring(completion_->loaded), failed = std::to_wstring(completion_->failed);
    if (completion_->failed == 0) return FormatText(completion_->reloaded ? IDS_RELOADED : IDS_OPENED, {loaded});
    if (completion_->loaded == 0) return FormatText(IDS_NONE_LOADED, {failed});
    return FormatText(completion_->reloaded ? IDS_RELOADED_PARTLY : IDS_OPENED_PARTLY, {loaded, failed});
}

// 複数のフォルダーを開くのをやめる。読み終えた分は一覧に残す。
void MainWindow::CancelOpening()
{
    opened_ = {};
    for (Batch& batch : batches_) {
        loader_->CancelFolder(batch.id);
        AnnounceListed(batch);
    }
    batches_.clear();
    if (std::exchange(showing_, 0) == 0) return;
    state_.FinishOpen(openRequest_, LoadError::Cancelled, nullptr);
    ShowState();
}

// 追加し終えたら、すでに一覧にあったフォルダーをまとめて知らせる(docs/behavior.md 5.7)。前の知らせとは置き換える
void MainWindow::AnnounceListed(Batch& batch)
{
    std::ranges::sort(batch.listed);
    std::ranges::sort(batch.added);
    const auto repeated = std::ranges::unique(batch.listed);
    batch.listed.erase(repeated.begin(), repeated.end());
    // 同じ操作で2度渡したものと、追加している間に一覧から外したものは除く
    std::erase_if(batch.listed, [&](uint64_t id) { return std::ranges::binary_search(batch.added, id) || !library_.IndexOf(id); });
    if (batch.listed.empty()) return;
    listed_ = std::move(batch.listed);
    UpdateNotice();
}

// 読み直すか一覧から外したフォルダーを、知らせから除く
void MainWindow::ForgetListed(std::vector<uint64_t> ids)
{
    if (listed_.empty()) return;
    std::ranges::sort(ids);
    std::erase_if(listed_, [&](uint64_t id) { return std::ranges::binary_search(ids, id); });
}

void MainWindow::ReloadListed()
{
    std::vector<size_t> indices;
    for (const uint64_t id : listed_)
        if (const std::optional<size_t> index = library_.IndexOf(id)) indices.push_back(*index);
    std::ranges::sort(indices);
    ReloadFolders(indices, true);
}

std::wstring MainWindow::ListedText() const
{
    constexpr size_t kLongest = 20; // 長い名前で、続きの文が隠れないようにする
    const std::optional<size_t> index = listed_.size() == 1 ? library_.IndexOf(listed_.front()) : std::nullopt;
    if (!index) return FormatText(IDS_ALREADY_LISTED_MANY, {std::to_wstring(listed_.size())});
    std::wstring name = FolderName(ToWide(library_.At(*index).path));
    if (name.size() > kLongest) {
        name.resize(IS_HIGH_SURROGATE(name[kLongest - 2]) ? kLongest - 2 : kLongest - 1);
        name += L'…';
    }
    return FormatText(IDS_ALREADY_LISTED, {name});
}

void MainWindow::OnLoaded()
{
    for (LoadedFolder& folder : loader_->TakeFolders()) arrived_.push_back(std::move(folder));
    while (!arrived_.empty() || !givenUp_.empty()) { // 途中で失敗しても、残りは次の機会に処理する
        if (!givenUp_.empty()) {
            const auto [id, error] = givenUp_.back();
            if (const std::optional<size_t> index = library_.IndexOf(id)) ApplyCheck(*index, error, nullptr, 1);
            givenUp_.pop_back();
        } else if (arrived_.front().id & kBatchBit) {
            LoadedFolder folder = std::move(arrived_.front());
            arrived_.pop_front();
            OnOpened(folder);
        } else {
            OnChecked(arrived_.front()); // 確認の結果は、やり直しても同じになる
            arrived_.pop_front();
        }
    }
    UpdateNotice();
    for (LoadedPage& page : loader_->TakePages()) {
        if (page.id != detailRequest_) continue;
        detailRequest_ = 0;
        // 失敗しても、今の画像を引き伸ばしたまま見られる。
        if (page.error == LoadError::None) view_->ShowDetail(std::make_shared<const Image>(std::move(page.image)));
        UpdateDetailCost();
    }
}

void MainWindow::OnOpened(LoadedFolder& folder)
{
    const auto batch = std::ranges::find(batches_, folder.id, &Batch::id);
    if (batch == batches_.end()) return;
    const LoadError error = folder.error;
    const bool hasPages = folder.pages != nullptr;
    LogFolder("opened", folder);
    RememberListing(folder);
    if (error != LoadError::None && batch->error == LoadError::None) batch->error = error;
    // 接続できないなど、後で開ける見込みがあれば、エラーのまま一覧に残す。
    const bool keep = error != LoadError::None && error != LoadError::NoImages && error != LoadError::NotFolder && error != LoadError::OutOfMemory;
    OpenTally::Result result = OpenTally::Result::Failed;
    if (folder.pages || keep) {
        const size_t count = library_.Count(), index = AddFolder(ToUtf8(folder.path));
        (library_.Count() != count ? batch->added : batch->listed).push_back(library_.At(index).id);
        if (library_.Count() == count) result = OpenTally::Result::Listed;
        else if (error == LoadError::None) result = OpenTally::Result::Added;
        if (library_.Count() != count) {
            SetFolderPages(index, error, std::move(folder.pages), folder.readConcurrency);
            if (listMode_) RefreshTiles(tiles_->Selected(), true);
        }
        if (showing_ == folder.id) ShowFolder(index, false);
        if (keep && library_.At(index).status == FolderStatus::Failed) {
            retries_.Failed(Describe(index), error, std::chrono::steady_clock::now());
            if (!retryTimer_ && retries_.Pending()) retryTimer_ = SetTimer(hwnd_, kRetryTimer, kRetryIntervalMs, nullptr) != 0;
        }
        SaveState();
    }
    if (!folder.last) batch->tally.Subfolder(result, folder.remaining, folder.unread);
    else if (error == LoadError::None && !hasPages) batch->tally.FinishParent(folder.unread);
    else batch->tally.Finish(result);
    if (folder.last) OpenNext(folder.id);
}

void MainWindow::LogPage(size_t index, size_t page) const
{
    const FolderEntry& entry = library_.At(index);
    const LoadError error = preloader_->Error({entry.id, page});
    if (error != LoadError::None && entry.pages && page < entry.pages->size())
        LogEvent(std::string("image: ") + ErrorName(error) + " " + entry.path + "\\" + PagePosition((*entry.pages)[page]));
}

// 保存場所で確かめた一覧を、複製の記録に伝える。preloader_ に渡す前に呼ぶ。
void MainWindow::RememberListing(const LoadedFolder& folder)
{
    if (folder.error == LoadError::None && folder.pages && records_.KeepMarks(PathKey(ToUtf8(folder.path)), *folder.pages)) { // なくなった画像の印
        recordsChanged_ = true;
        SaveSoon();
    }
    if (copies_ && folder.error == LoadError::None && folder.pages && !folder.pages->empty()) copies_->SetListing(ToUtf8(folder.path), folder.pages, folder.external);
}

// 複製の記録があれば、保存場所の応答を待たずに、前回の一覧で表示する(docs/behavior.md 3.2)。
void MainWindow::ShowCopy(size_t index)
{
    const LoadError error = library_.At(index).error;
    const PageList pages = copies_ ? copies_->Listing(library_.At(index).path) : nullptr;
    if (!pages || pages->empty() || library_.At(index).status == FolderStatus::Ready) return;
    if (error == LoadError::NoImages || error == LoadError::NotFolder || error == LoadError::Cancelled) return; // 保存場所の答えか、利用者の指示に従う
    SetFolderPages(index, LoadError::None, pages, kUnknownReads);
    if (library_.At(index).status != FolderStatus::Ready) return; // メモリかスレッドが足りない
    library_.SetFromCopy(index);
    if (error != LoadError::None) library_.SetCheckResult(index, error); // 確認には、もう失敗している
    if (listMode_) UpdateThumbnails();
    UpdateNotice();
}

// 複製の記録を読んだか、複製の状態が変わった。
void MainWindow::OnCopies()
{
    if (!copies_) return;
    std::vector<std::string> keys = copies_->TakeLoaded();
    std::ranges::sort(keys);
    for (size_t i = 0; i < library_.Count(); ++i)
        if (std::ranges::binary_search(keys, library_.At(i).key)) ShowCopy(i);
    const std::vector<std::wstring> cleared = copies_->TakeCleared();
    for (const std::wstring& path : cleared)
        std::erase_if(settings_.oldFolders, [&](const std::string& folder) { return folder == ToUtf8(path); });
    if (!cleared.empty() && store_) store_->SaveSettings(settings_);
    if (!keys.empty()) ReplanSoon(); // 先に確かめ終えたフォルダーでも、複製を使えるようにする
    UpdateNotice();
}

// 一覧を保存できないまま終わろうとしたら、試し直すか、そのまま終えるかを選べるようにする(docs/spec.md 7.5)。
bool MainWindow::ConfirmExit()
{
    if (exiting_) return false; // もう尋ねている
    if (!store_ || !store_->Failing()) return true; // 普段は待たない。終了の処理の中で書き終える
    RememberPosition();
    SaveState();
    const FlagScope asking(exiting_);
    while (!store_->Flush(kExitSaveTimeout)) {
        if (confirmExit_) return confirmExit_(hwnd_);
        const bool list = store_->StateFailing(), settings = store_->SettingsFailing();
        const std::wstring title = LoadText(IDS_APP_NAME),
                           text = LoadText(list ? IDS_EXIT_UNSAVED : settings ? IDS_EXIT_SETTINGS_UNSAVED : IDS_EXIT_RECORDS_UNSAVED),
                           detail = LoadText(list ? IDS_EXIT_UNSAVED_DETAIL : settings ? IDS_EXIT_SETTINGS_DETAIL : IDS_EXIT_RECORDS_DETAIL),
                           retry = LoadText(IDS_RETRY_SAVE), leave = LoadText(IDS_EXIT_WITHOUT_SAVING);
        const TASKDIALOG_BUTTON buttons[] = {{IDRETRY, retry.c_str()}, {IDOK, leave.c_str()}};
        TASKDIALOGCONFIG config{sizeof config};
        config.hwndParent = hwnd_;
        config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
        config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
        config.pszWindowTitle = title.c_str();
        config.pszMainIcon = TD_WARNING_ICON;
        config.pszMainInstruction = text.c_str();
        config.pszContent = detail.c_str();
        config.cButtons = static_cast<UINT>(std::size(buttons));
        config.pButtons = buttons;
        config.nDefaultButton = IDRETRY;
        int pressed = 0;
        if (const HRESULT hr = TaskDialogIndirect(&config, &pressed, nullptr, nullptr); FAILED(hr)) {
            LogFailure("TaskDialogIndirect", static_cast<DWORD>(hr));
            return true; // 確認できないときも、終了はできるようにする
        }
        if (pressed != IDRETRY) return pressed == IDOK;
        if (!store_) return true; // 尋ねている間に、Windows の終了か更新で書き終えた
    }
    return true;
}

void MainWindow::SetFolderPages(size_t index, LoadError error, PageList pages, int readConcurrency)
{
    const uint64_t id = library_.At(index).id;
    if (error == LoadError::None && (!pages || pages->empty())) error = LoadError::NoImages;
    if (error == LoadError::None) {
        try {
            library_.SetPages(index, pages);
            preloader_->SetFolder(id, ToWide(library_.At(index).path), std::move(pages), readConcurrency);
        } catch (const std::exception& e) { // メモリかスレッドが足りない。開き直せるように、理由を示す
            LogFailure(e.what(), 0);
            error = LoadError::OutOfMemory;
        }
    }
    if (error != LoadError::None) {
        library_.SetError(index, error);
        preloader_->RemoveFolder(id);
    }
    if (id == current_ && !listMode_) {
        ApplyFolder();
    } else {
        tiles_->Redraw(index);
        ReplanSoon();
    }
}

ReloadFolder MainWindow::Describe(size_t index) const
{
    const FolderEntry& entry = library_.At(index);
    return {entry.id, ToUtf8(ConnectionName(ToWide(entry.path)))};
}

// フォルダーを確かめる順番に加える。shown は、利用者が求めたもの。その後 StartChecks を呼ぶ。
void MainWindow::Check(size_t index, bool urgent, bool shown)
{
    ReloadFolder folder = Describe(index);
    const uint64_t id = folder.id;
    if (shown) retries_.Reset(folder.connection);
    reloads_.Add(std::move(folder), urgent, shown);
    const bool viewing = id == current_ && !listMode_;
    if (shown && library_.At(index).status == FolderStatus::Failed) {
        library_.SetReading(index);
        if (viewing) ApplyFolder();
        else tiles_->Redraw(index);
    } else if (shown && viewing && state_.CurrentScreen() == Screen::Error && state_.Pages()) {
        state_.Refresh(state_.Pages(), state_.Position().Index(), true); // 失敗したページを「読み込み中」に変える
        ResetWaiting();
        ShowPageSoon();
    }
    StartChecks();
}

void MainWindow::StartChecks()
{
    if (!loader_) return;
    for (const uint64_t id : reloads_.TakeReady()) {
        const std::optional<size_t> index = library_.IndexOf(id);
        if (!index) {
            reloads_.Cancel(id);
            continue;
        }
        const FolderEntry& entry = library_.At(*index);
        // 最初に開いたときに失敗したものは、画像のない親フォルダーかもしれない。
        const bool unread = entry.status == FolderStatus::Reading && entry.lastViewed.empty() && reloads_.Shown(id);
        try {
            loader_->OpenFolder(id, ToWide(entry.path), {unread, reloads_.Urgent(id)});
        } catch (const std::exception& e) { // メモリかスレッドが足りない
            LogFailure(e.what(), 0);
            LoadedFolder failed;
            failed.id = id;
            failed.error = LoadError::OutOfMemory;
            arrived_.push_back(std::move(failed));
            SetTimer(hwnd_, kRecoverTimer, kRecoverDelayMs, nullptr);
        }
    }
}

void MainWindow::OnChecked(LoadedFolder& folder)
{
    if (!reloads_.Active(folder.id)) return; // 中止した後に届いた
    LogFolder("checked", folder);
    const std::optional<size_t> index = library_.IndexOf(folder.id);
    if (!index) {
        reloads_.Cancel(folder.id);
        StartChecks();
        return;
    }
    if (!folder.last) {
        OnSubfolder(folder);
        return;
    }
    const ReloadFolder described = Describe(*index);
    RememberListing(folder);
    const bool parent = folder.error == LoadError::None && !folder.pages;
    if (parent) FinishParent(*index);
    else ApplyCheck(*index, folder.error, folder.pages, folder.readConcurrency);
    givenUp_.reserve(givenUp_.size() + reloads_.Count());
    for (const uint64_t id : reloads_.Finish(folder.id, folder.error)) {
        loader_->CancelFolder(id);
        givenUp_.emplace_back(id, folder.error);
    }
    if (const auto finished = reloads_.TakeFinished()) Complete(finished->total - finished->failed, finished->failed, true);
    if (folder.error == LoadError::None) retries_.Succeeded(described);
    else retries_.Failed(described, folder.error, std::chrono::steady_clock::now());
    if (!retryTimer_ && retries_.Pending()) retryTimer_ = SetTimer(hwnd_, kRetryTimer, kRetryIntervalMs, nullptr) != 0;
    StartChecks();
}

// 開けなかった親フォルダーを読み直したら、画像のあるサブフォルダーが見つかった。
void MainWindow::OnSubfolder(const LoadedFolder& folder)
{
    RememberListing(folder);
    const size_t count = library_.Count(), index = AddFolder(ToUtf8(folder.path));
    if (library_.Count() == count && library_.At(index).status == FolderStatus::Ready) return;
    SetFolderPages(index, folder.error, folder.pages, folder.readConcurrency);
    if (listMode_) RefreshTiles(tiles_->Selected(), true);
}

void MainWindow::FinishParent(size_t index)
{
    const std::string prefix = library_.At(index).key + "\\";
    const uint64_t id = library_.At(index).id;
    const bool viewing = id == current_ && !listMode_;
    for (size_t i = 0; viewing && i < library_.Count(); ++i) {
        if (!library_.At(i).key.starts_with(prefix)) continue;
        ShowFolder(i, false);
        index = *library_.IndexOf(id); // 絞り込みを解除して、並びが変わることがある
        break;
    }
    library_.Remove(index);
    ForgetListed({id});
    preloader_->RemoveFolder(id);
    if (listMode_) RefreshTiles(tiles_->Selected() - (tiles_->Selected() > index ? 1 : 0), true);
    SaveState();
    Replan();
}

// 確認の結果を反映する。正常だったフォルダーで失敗したら、前の内容を残す。
void MainWindow::ApplyCheck(size_t index, LoadError error, const PageList& pages, int readConcurrency)
{
    const FolderEntry& entry = library_.At(index);
    if (entry.status == FolderStatus::Ready && error != LoadError::None) {
        library_.SetCheckResult(index, error);
        tiles_->Redraw(index);
        // 失敗していたページを読み直すために、結果を待っていた
        if (entry.id == current_ && !listMode_ && state_.CurrentScreen() == Screen::Loading && state_.Pages()) StartPage();
    } else if (entry.status == FolderStatus::Failed && error == entry.error) {
        return;
    } else if (entry.status == FolderStatus::Ready && pages && !pages->empty()) {
        ApplyChanges(index, pages, readConcurrency);
    } else {
        SetFolderPages(index, error, pages, readConcurrency);
    }
}

// 前回との違いだけを反映し、変わっていない画像は使い続ける(docs/behavior.md 8.4)。
void MainWindow::ApplyChanges(size_t index, const PageList& pages, int readConcurrency, const std::string& next)
{
    RememberPosition();
    if (!next.empty()) library_.SetLastViewed(index, next);
    const uint64_t id = library_.At(index).id;
    const FolderDiff diff = CompareFolders(*library_.At(index).pages, *pages);
    const bool copied = library_.At(index).fromCopy;
    const bool viewing = id == current_ && !listMode_ && state_.Pages();
    const std::string shown = viewing ? state_.PageId() : std::string();
    const size_t before = library_.Representative(index);
    if (diff.same && !copied) { // 複製で表示していたら、分かった並列数で読み直す
        library_.SetCheckResult(index, LoadError::None);
        preloader_->RetryFolder(id);
    } else {
        try {
            preloader_->SetFolder(id, ToWide(library_.At(index).path), pages, readConcurrency, diff.previous);
            if (diff.same) preloader_->RetryFolder(id);
            library_.UpdatePages(index, pages, diff);
        } catch (const std::exception& e) { // メモリかスレッドが足りない
            LogFailure(e.what(), 0);
            SetFolderPages(index, LoadError::OutOfMemory, nullptr, readConcurrency);
            return;
        }
    }
    const size_t after = library_.Representative(index);
    const bool updated = !diff.same && diff.previous[after] != before;
    if (updated) thumbnails_->Invalidate(id);
    if (!viewing) {
        tiles_->Redraw(index);
        if (diff.same) {
            ReplanSoon();
            return;
        }
        if (listMode_) UpdateThumbnails();
        ReplanSoon();
    } else if (!diff.same || copied || state_.CurrentScreen() != Screen::Page) {
        RefreshPage(after, PagePosition((*pages)[after]) == shown, updated);
    }
}

// 差し替わった一覧の page を表示する。同じページなら、読み直すまで今の画像を残す。
void MainWindow::RefreshPage(size_t page, bool samePage, bool updated)
{
    const std::optional<size_t> index = CurrentIndex();
    if (!index) return;
    state_.Refresh(library_.At(*index).pages, page, samePage);
    if (!samePage || updated) {
        detailRequest_ = 0;
        view_->ResetZoom();
    }
    UpdateBar();
    settled_ = true;
    if (samePage && !updated && state_.CurrentScreen() == Screen::Page) Replan(); // 倍率も位置もそのまま
    else StartPage();
}

void MainWindow::Reload()
{
    if (listMode_ && library_.Count() > 0) {
        if (library_.Shown() == 0) return; // 絞り込みに当てはまるものがない
        std::vector<size_t> selected = tiles_->SelectedAll();
        if (selected.empty()) selected = {tiles_->Selected()};
        ReloadFolders(selected, true);
        return;
    }
    if (const std::optional<size_t> index = CurrentIndex()) {
        ForgetListed({current_});
        Check(*index, true, true);
    }
    UpdateNotice();
}

void MainWindow::ReloadAll()
{
    std::vector<size_t> all(library_.Count());
    std::iota(all.begin(), all.end(), size_t{0});
    ReloadFolders(all, false);
}

void MainWindow::ReloadFolders(const std::vector<size_t>& indices, bool urgent)
{
    std::vector<uint64_t> ids;
    ids.reserve(indices.size());
    for (const size_t i : indices) ids.push_back(library_.At(i).id);
    ForgetListed(std::move(ids));
    ClearCompletion();
    for (const size_t i : indices) {
        ReloadFolder folder = Describe(i);
        retries_.Reset(folder.connection);
        reloads_.Add(std::move(folder), urgent, true);
        if (library_.At(i).status != FolderStatus::Failed) continue;
        library_.SetReading(i);
        if (library_.At(i).id == current_ && !listMode_) ApplyFolder();
        else tiles_->Redraw(i);
    }
    StartChecks();
    UpdateNotice();
}

// 1つのフォルダーの確認をやめる。前の内容があれば、そのまま使う。
void MainWindow::StopReading(size_t index)
{
    const uint64_t id = library_.At(index).id;
    reloads_.Cancel(id);
    loader_->CancelFolder(id);
    if (library_.At(index).status == FolderStatus::Reading) SetFolderPages(index, LoadError::Cancelled, nullptr, 1);
    StartChecks();
}

void MainWindow::CancelLoading()
{
    const std::optional<size_t> index = CurrentIndex();
    if (listMode_ || state_.CurrentScreen() != Screen::Loading) {
        for (const uint64_t id : reloads_.CancelShown()) {
            loader_->CancelFolder(id);
            const std::optional<size_t> cancelled = library_.IndexOf(id);
            if (cancelled && library_.At(*cancelled).status == FolderStatus::Reading) SetFolderPages(*cancelled, LoadError::Cancelled, nullptr, 1);
        }
        StartChecks();
    } else if (showing_) {
        // 開いている途中のフォルダー。後で読み直せるように、一覧に残す。
        const auto batch = std::ranges::find(batches_, showing_, &Batch::id);
        loader_->CancelFolder(showing_);
        showing_ = 0;
        if (batch == batches_.end()) return;
        const std::wstring path = std::move(batch->current);
        batches_.erase(batch);
        FinishOpening();
        const size_t added = AddFolder(ToUtf8(path));
        if (library_.At(added).status == FolderStatus::Reading) library_.SetError(added, LoadError::Cancelled);
        ShowFolder(added, false);
        SaveState();
    } else if (index && !state_.Pages()) {
        StopReading(*index);
    } else if (index) {
        StopReading(*index);
        preloader_->Interrupt({current_, state_.Position().Index()});
        if (!pageRequest_) pageRequest_ = state_.BeginPage();
        ShowPage();
        Replan();
    }
    UpdateNotice();
}

void MainWindow::StartSignIn()
{
    if (!signingIn_.empty()) return;
    std::optional<size_t> index = listMode_ ? std::nullopt : CurrentIndex();
    for (size_t i = 0; listMode_ && !index && i < library_.Shown(); ++i)
        if (library_.At(i).error == LoadError::Authentication) index = i;
    if (!index) return;
    const std::string connection = Describe(*index).connection;
    try {
        background_.Submit({1, L"", true, [box = signInBox_, signIn = signIn_, owner = hwnd_, path = ToWide(library_.At(*index).path)](const std::stop_token&) {
            SignInResult result = SignInResult::Failed;
            try {
                result = signIn(owner, path);
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0);
            }
            {
                const std::scoped_lock lock(box->mutex);
                box->result = result;
            }
            if (!PostMessageW(owner, kSignedInMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 終了した
        }});
        signingIn_ = connection;
    } catch (const std::system_error& e) {
        LogFailure(e.what(), 0);
    }
    UpdateNotice();
}

void MainWindow::OnSignedIn()
{
    std::optional<SignInResult> result;
    {
        const std::scoped_lock lock(signInBox_->mutex);
        result.swap(signInBox_->result);
    }
    if (!result) return;
    LogEvent(*result == SignInResult::Connected ? "sign-in: connected" : *result == SignInResult::Cancelled ? "sign-in: cancelled" : "sign-in: failed");
    const std::string connection = std::exchange(signingIn_, {});
    // 取り消したか失敗したときは試さない。繰り返すと、アカウントがロックされることがある。
    for (size_t i = 0; *result == SignInResult::Connected && i < library_.Count(); ++i) {
        const bool viewing = library_.At(i).id == current_ && !listMode_;
        const bool failed = library_.At(i).error == LoadError::Authentication ||
                            (viewing && state_.CurrentScreen() == Screen::Error && state_.Error() == LoadError::Authentication);
        if (failed && Describe(i).connection == connection) Check(i, viewing, true);
    }
    UpdateNotice();
}

// 取り外したドライブが戻ったら、自動で読み直す。
void MainWindow::OnDeviceChange(WPARAM event, LPARAM data)
{
    const auto* header = reinterpret_cast<const DEV_BROADCAST_HDR*>(data);
    if (event != DBT_DEVICEARRIVAL || !header || header->dbch_devicetype != DBT_DEVTYP_VOLUME) return;
    const DWORD drives = reinterpret_cast<const DEV_BROADCAST_VOLUME*>(header)->dbcv_unitmask;
    for (size_t i = 0; i < library_.Count(); ++i) {
        const FolderEntry& entry = library_.At(i);
        const bool viewing = entry.id == current_ && !listMode_ && state_.CurrentScreen() == Screen::Error;
        if (entry.error != LoadError::DriveMissing && !(viewing && state_.Error() == LoadError::DriveMissing)) continue;
        const std::string drive = Describe(i).connection; // 「e:」の形
        if (drive.size() == 2 && drive[0] >= 'a' && drive[0] <= 'z' && (drives >> (drive[0] - 'a') & 1)) Check(i, false, false);
    }
}

void MainWindow::ResetWaiting()
{
    KillTimer(hwnd_, kSlowTimer);
    waiting_ = slow_ = loadingShown_ = false;
    progressDone_ = slowDone_ = 0;
}

void MainWindow::UpdateNotice()
{
    if (!notice_) return;
    NoticeState state;
    const std::optional<size_t> index = CurrentIndex();
    state.progress = reloads_.ShownProgress();
    const bool checking = !listMode_ && index && library_.At(*index).fromCopy && reloads_.Active(current_);
    if (!checking) {
        if (checkingTimer_) KillTimer(hwnd_, kCheckingTimer);
        checkingTimer_ = checkingShown_ = false;
    } else if (!checkingShown_ && !checkingTimer_) {
        checkingTimer_ = SetTimer(hwnd_, kCheckingTimer, kCheckingDelayMs, nullptr) != 0;
    }
    if (state.progress.total == 0) {
        if (noticeTimer_) KillTimer(hwnd_, kNoticeTimer);
        noticeTimer_ = reloadShown_ = false;
    } else if (!reloadShown_ && !noticeTimer_) {
        noticeTimer_ = SetTimer(hwnd_, kNoticeTimer, kNoticeDelayMs, nullptr) != 0;
    }
    if (Opening().total == 0) {
        if (openingTimer_) KillTimer(hwnd_, kOpeningTimer);
        openingTimer_ = false;
        opening_ = {};
    } else if (!openingTimer_) {
        openingTimer_ = SetTimer(hwnd_, kOpeningTimer, kNoticeDelayMs, nullptr) != 0;
    }
    state.list = listMode_;
    state.screen = state_.CurrentScreen();
    state.pageError = state_.Error();
    state.registered = index.has_value();
    state.loadingShown = loadingShown_;
    state.waitingForFolder = showing_ != 0 || (index && (!state_.Pages() || reloads_.Shown(current_)));
    state.slow = slow_;
    state.reloading = reloadShown_;
    state.checking = checkingShown_;
    state.orderLocked = orderLocked_;
    state.alreadyListed = !listed_.empty();
    if (export_ != ExportState::Running || exportShown_) state.exported = export_;
    if (deletionShown_) state.deletion = deletionState_;
    state.filtered = !filter_.Empty() && library_.Count() > 0;
    state.noMatch = state.filtered && library_.Shown() == 0;
    bar_->SetFilter(library_.Count() > 0 && (!store_ || stateLoaded_), state.filtered);
    if (index) {
        state.folderError = library_.At(*index).error;
        state.fromCopy = library_.At(*index).fromCopy;
        const PageKey page{current_, state_.Position().Index()};
        state.reducedShown = !listMode_ && state.screen == Screen::Page && preloader_ && preloader_->Error(page) != LoadError::None;
    }
    // 全画面では、見るのを妨げないように出さない。閲覧はそのまま続けられる
    if (!beforeFullscreen_) {
        state.opening = opening_.total > 0;
        state.updateAvailable = update_.status == UpdateStatus::Available && !update_.postponed;
        state.updateNotOpened = update_.openFailed;
        if (completion_) state.completion = completion_->failed > 0 ? CompletionState::Partly : CompletionState::Done;
        const CopyStore::Status status = copies_ ? copies_->State() : CopyStore::Status::Ok;
        state.storage = store_ && store_->Failing()                    ? StorageState::SaveFailed
                        : status == CopyStore::Status::Unavailable ? StorageState::CopyUnavailable
                        : status == CopyStore::Status::LowSpace    ? StorageState::LowSpace
                                                                   : StorageState::Ok;
    }
    for (size_t i = 0; listMode_ && !state.signInNeeded && i < library_.Shown(); ++i)
        state.signInNeeded = library_.At(i).error == LoadError::Authentication;

    const Notice notice = MakeNotice(state);
    shownNotice_ = notice.text;
    NoticeBar::Content content;
    content.centered = notice.centered;
    content.signInEnabled = signingIn_.empty();
    if (notice.reload) content.commands.push_back(IDC_RELOAD);
    if (notice.signIn) content.commands.push_back(IDC_SIGN_IN);
    if (notice.cancel) content.commands.push_back(IDC_CANCEL_LOADING);
    if (notice.settings) content.commands.push_back(IDC_SETTINGS);
    if (notice.unfilter) content.commands.push_back(IDC_CLEAR_FILTER);
    if (notice.dismiss) content.commands.insert(content.commands.end(), {IDC_RELOAD_LISTED, IDC_DISMISS});
    if (notice.update) content.commands.insert(content.commands.end(), {IDC_UPDATE_START, IDC_UPDATE_LATER});
    content.done = notice.done;
    if (notice.text == NoticeText::UpdateAvailable) content.text = FormatText(IDS_UPDATE_AVAILABLE, {ToWide(FormatVersion(update_.latest))});
    if (notice.text == NoticeText::UpdateNotOpened) content.text = LoadText(IDS_UPDATE_NOT_OPENED);
    if (notice.text == NoticeText::Opening) {
        content.text = FormatText(IDS_OPENING, {std::to_wstring(opening_.done), std::to_wstring(opening_.total)});
        content.progress = static_cast<int>(opening_.done * 1000 / opening_.total);
    }
    if (notice.text == NoticeText::Completed) content.text = CompletionText();
    if (notice.text == NoticeText::AlreadyListed) content.text = ListedText();
    if (notice.text == NoticeText::Reloading) content.text = LoadText(IDS_RELOADING);
    if (notice.text == NoticeText::Progress) {
        content.progress = static_cast<int>(state.progress.done * 1000 / state.progress.total);
        content.text = FormatText(IDS_RELOAD_PROGRESS, {std::to_wstring(state.progress.done), std::to_wstring(state.progress.total),
                                                        std::to_wstring(state.progress.failed)});
    }
    if (notice.text == NoticeText::Reason) {
        content.text = LoadText(ErrorText(notice.reason, false));
        if (!listMode_) content.text = FormatText(notice.copy ? IDS_COPY_SHOWN : IDS_STALE, {content.text});
    }
    if (notice.text == NoticeText::Checking) content.text = LoadText(IDS_CHECKING);
    if (notice.text == NoticeText::Reduced) content.text = LoadText(IDS_REDUCED_SHOWN);
    if (notice.text == NoticeText::LowSpace) content.text = LoadText(IDS_LOW_SPACE);
    if (notice.text == NoticeText::CopyUnavailable) content.text = LoadText(IDS_COPY_UNAVAILABLE);
    if (notice.text == NoticeText::SaveFailed) content.text = LoadText(store_->StateFailing() ? IDS_SAVE_FAILED : store_->SettingsFailing() ? IDS_SETTINGS_UNSAVED : IDS_RECORDS_UNSAVED);
    if (notice.text == NoticeText::OrderLocked) content.text = LoadText(IDS_ORDER_LOCKED);
    if (notice.text == NoticeText::FilterLocked) content.text = LoadText(IDS_FILTER_LOCKED);
    if (notice.text == NoticeText::NoMatch) content.text = LoadText(IDS_NO_MATCH);
    if (notice.text == NoticeText::Exporting) content.text = LoadText(IDS_EXPORTING);
    if (notice.text == NoticeText::Exported) content.text = FormatText(IDS_EXPORTED, {std::to_wstring(exportCount_)});
    if (notice.text == NoticeText::ExportFailed) content.text = LoadText(IDS_EXPORT_FAILED);
    if (notice.text == NoticeText::MarksChecking) content.text = LoadText(IDS_DELETE_CHECKING);
    if (notice.text == NoticeText::Deleting && deletion_) content.text = FormatText(IDS_DELETING, {ToWide(FormatCount(deletion_->done)), ToWide(FormatCount(deletion_->total))});
    if (notice.text == NoticeText::DeleteStopping) content.text = LoadText(IDS_DELETE_STOPPING);
    if (notice.text == NoticeText::DeleteFinished) content.text = deletionText_;
    if (notice.text == NoticeText::LinkRefused) content.text = LoadText(IDS_MARK_LINK);
    if (notice.text == NoticeText::Filtered) {
        std::wstring conditions;
        for (int rating = kMaxRating; rating >= 0; --rating)
            if (filter_.ratings.Contains(rating))
                conditions += (conditions.empty() ? L"" : L"、") + (rating ? FormatText(IDS_RATING_SHORT, {std::to_wstring(rating)}) : LoadText(IDS_RATING_NONE));
        if (filter_.viewed != ViewedFilter::Any) {
            if (!conditions.empty()) conditions += L" / ";
            conditions += filter_.viewed == ViewedFilter::Never ? LoadText(IDS_FILTER_NEVER)
                                                                : FormatText(filter_.viewed == ViewedFilter::Within ? IDS_FILTER_WITHIN : IDS_FILTER_NOT_WITHIN, {std::to_wstring(filter_.days)});
        }
        content.text = FormatText(IDS_FILTERED, {conditions});
    }
    const bool focused = notice_->HasFocus();
    if (!notice_->Show(std::move(content))) return;
    Layout();
    if (focused && !notice_->HasFocus()) SetFocus(Content());
}

void MainWindow::ShowFolder(size_t index, bool retry)
{
    RememberPosition();
    EndView();
    showing_ = 0;
    if (export_ == ExportState::Failed) export_ = ExportState::None; // 失敗の知らせは、ここまで残す
    if (!DeletionBusy()) SetDeletionState(DeletionState::None);
    if (index >= library_.Shown()) { // 絞り込みで隠れているものを開いた
        const uint64_t id = library_.At(index).id;
        ClearFilter();
        index = *library_.IndexOf(id);
    }
    current_ = library_.At(index).id;
    if (copies_) copies_->Touch(library_.At(index).path);
    SetListMode(false);
    ApplyFolder();
    SaveSoon();
    // 前に失敗したフォルダーは、開くたびに確かめる。認証エラーは、アカウントがロックされないように除く。
    const LoadError error = library_.At(index).error;
    if (retry && error != LoadError::None && error != LoadError::Authentication) Check(index, true, false);
    UpdateNotice();
}

// 閲覧中のフォルダーを、一覧が持つ今の状態に合わせて表示する。
void MainWindow::ApplyFolder()
{
    const std::optional<size_t> index = CurrentIndex();
    if (!index) return;
    HideRating(); // 前のフォルダーの評価
    const FolderEntry& entry = library_.At(*index);
    pageRequest_ = detailRequest_ = 0;
    openRequest_ = state_.BeginOpen(entry.path);
    // 確認に失敗していても、前の内容があれば表示する。理由は帯に出る
    const LoadError error = entry.status == FolderStatus::Failed ? entry.error : LoadError::None;
    if (entry.status != FolderStatus::Reading) state_.FinishOpen(openRequest_, error, entry.pages, library_.Representative(*index));
    UpdateTitle();
    UpdateBar();
    settled_ = true;
    ResetWaiting();
    if (entry.status == FolderStatus::Ready) {
        StartPage();
        return;
    }
    if (entry.status == FolderStatus::Failed) ShowState();
    else ShowPageSoon();
    Replan();
}

void MainWindow::MoveFolder(int delta)
{
    if (const std::optional<size_t> next = NextFolder(delta)) ShowFolder(*next);
}

// 表示中のフォルダーで、小さい画像を引き伸ばすか
bool MainWindow::Stretched() const
{
    const std::optional<size_t> index = CurrentIndex();
    return index && records_.Stretch(library_.At(*index).key);
}

void MainWindow::ToggleStretch()
{
    const std::optional<size_t> index = CurrentIndex();
    if (!index || listMode_ || (store_ && !stateLoaded_)) return; // 前の記録を、まだ読んでいない
    records_.SetStretch(library_.At(*index).path, !Stretched());
    recordsChanged_ = true;
    view_->SetStretch(Stretched());
    SaveSoon();
}

std::optional<size_t> MainWindow::NextFolder(int delta) const
{
    const size_t count = library_.Shown();
    // 開けなかったフォルダーの表示中は、一覧の末尾の次にいるものとして扱う。
    const size_t here = CurrentIndex().value_or(count);
    if (delta < 0 ? here == 0 : here + 1 >= count) return std::nullopt;
    return delta < 0 ? here - 1 : here + 1;
}

// 一覧で選んだフォルダーを外す。2件以上なら、件数を示して確認する(docs/spec.md 4.1)。
void MainWindow::RemoveSelected(const std::vector<size_t>& indices)
{
    if (editing_) return;
    if (indices.size() < 2) {
        RemoveFolders(indices);
        return;
    }
    std::vector<uint64_t> ids; // 確認の画面を出している間に、並びが変わることがある
    ids.reserve(indices.size());
    for (const size_t index : indices) ids.push_back(library_.At(index).id);
    {
        const FlagScope asking(editing_);
        const bool agreed = confirmRemove_ ? confirmRemove_(hwnd_, ids.size())
                                           : Confirm(hwnd_, LoadText(IDS_APP_NAME), FormatText(IDS_REMOVE_CONFIRM, {std::to_wstring(ids.size())}),
                                                     LoadText(IDS_REMOVE_CONFIRM_DETAIL), LoadText(IDS_REMOVE_CONFIRM_REMOVE));
        if (!agreed || !hwnd_) return; // 後者は、画面を出している間に終了した
    }
    std::ranges::sort(ids);
    std::vector<size_t> now;
    now.reserve(ids.size());
    for (size_t i = 0; i < library_.Count(); ++i)
        if (std::ranges::binary_search(ids, library_.At(i).id)) now.push_back(i);
    RemoveFolders(now);
}

// 全画面で表示中のフォルダーを一覧から外し、次のフォルダーを表示する。最後なら前、残りがなければ一覧に戻る(docs/behavior.md 3.4)。
void MainWindow::RemoveViewing()
{
    const std::optional<size_t> index = CurrentIndex();
    if (editing_ || !beforeFullscreen_ || listMode_ || !index) return;
    const uint64_t id = current_;
    const std::optional<size_t> next = NextFolder(1);
    if (const std::optional<size_t> shown = next ? next : NextFolder(-1)) {
        ShowFolder(*shown);
    } else {
        SetFullscreen(false);
        ShowList();
    }
    if (const std::optional<size_t> left = library_.IndexOf(id)) RemoveFolders({*left});
}

// indices は昇順
void MainWindow::RemoveFolders(const std::vector<size_t>& indices)
{
    if (indices.empty() || indices.back() >= library_.Count()) return;
    std::vector<uint64_t> ids;
    ids.reserve(indices.size());
    for (const size_t index : indices) ids.push_back(library_.At(index).id);
    std::ranges::sort(ids);
    library_.Remove(indices);
    ForgetListed(ids);
    for (const uint64_t id : ids) reloads_.Cancel(id);
    loader_->CancelFolders(ids);
    preloader_->RemoveFolders(ids);
    if (std::ranges::find(ids, current_) != ids.end()) {
        EndView();
        current_ = 0;
        pageRequest_ = detailRequest_ = 0;
        state_.Close();
        ShowState();
        UpdateBar();
    }
    if (listMode_) RefreshTiles(indices.back() + 1 - indices.size()); // 最後に外した位置へ来たタイル
    StartChecks(); // 確認中だったら、同じ接続先の次へ進む
    UpdateNotice();
    SaveState();
    Replan();
}

std::optional<size_t> MainWindow::MoveTiles(const std::vector<size_t>& indices, size_t before)
{
    std::optional<size_t> landed;
    try {
        landed = library_.Move(indices, before);
        SaveState();
        ReplanSoon();
    } catch (const std::bad_alloc&) {
        OnOutOfMemory();
    }
    return landed;
}

void MainWindow::ShowList()
{
    if (listMode_) return;
    RememberPosition();
    showing_ = 0;
    if (state_.CurrentScreen() == Screen::Error && !current_) state_.Close(); // 開けなかったフォルダーは、一覧に残らない
    detailRequest_ = 0;
    view_->ResetZoom();
    EndView();
    SetListMode(true);
    RenewFilterDate();
    ArrangeFolders(); // 閲覧中のフォルダーも、当てはまらなければ隠す
    RefreshTiles(CurrentIndex() ? TileOf(current_) : library_.Count());
    SetWindowTextW(hwnd_, LoadText(IDS_APP_NAME).c_str());
    UpdateBar();
    Replan();
    SaveSoon();
}

void MainWindow::SetListMode(bool list)
{
    const bool focused = !bar_->HasFocus();
    listMode_ = list;
    KillTimer(hwnd_, kLoadingTimer);
    loadingTimer_ = false;
    ResetWaiting();
    const HWND shown = Content(), hidden = shown == view_->Handle() ? tiles_->Handle() : view_->Handle();
    ShowWindow(shown, SW_SHOWNA);
    ShowWindow(hidden, SW_HIDE);
    if (focused && GetActiveWindow() == hwnd_) SetFocus(shown);
    if (list && std::exchange(edgeVisible_, false)) Layout();
    UpdateNotice();
}

// 一覧の件数が変わったか、一覧を開いた。1件もなければ、案内を表示する。
void MainWindow::RefreshTiles(size_t selected, bool keep)
{
    if (library_.Count() == 0) {
        state_.Close();
        ShowState();
    }
    tiles_->Reset(library_.Shown(), selected, keep);
    SetListMode(listMode_);
    UpdateThumbnails();
}

// 今の画面で、操作の対象になる子ウィンドウ
HWND MainWindow::Content() const { return listMode_ && library_.Count() > 0 ? tiles_->Handle() : view_->Handle(); }

FolderTiles::Tile MainWindow::DescribeTile(size_t index) const
{
    FolderTiles::Tile tile;
    if (index >= library_.Count()) return tile; // 外す途中でメモリが足りなくなり、件数を伝え直す前
    const FolderEntry& entry = library_.At(index);
    tile.name = FolderName(ToWide(entry.path));
    tile.rating = records_.Rating(entry.key);
    tile.marks = records_.Marks(entry.key).size();
    if (entry.status == FolderStatus::Failed) {
        tile.message = LoadText(ErrorText(entry.error, false));
        tile.action = LoadText(IDS_RELOAD);
        return tile;
    }
    tile.picture = thumbnails_->Find(entry.id);
    if (entry.error != LoadError::None) tile.message = LoadText(ErrorText(entry.error, false)); // 前の内容を表示している
    tile.badge = entry.fromCopy ? LoadText(IDS_COPY_BADGE) : L"!";
    if (entry.status == FolderStatus::Reading && reloads_.Shown(entry.id)) tile.action = LoadText(IDS_CANCEL_LOADING);
    if (tile.picture || !tile.message.empty()) return tile;
    const LoadError error = preloader_->Error({entry.id, library_.Representative(index)});
    tile.message = LoadText(error == LoadError::None ? IDS_LOADING : ErrorText(error, true));
    if (error != LoadError::None) tile.action = LoadText(IDS_RELOAD);
    return tile;
}

// 見えている範囲と、その前後1画面のタイルの画像を用意する。
void MainWindow::UpdateThumbnails()
{
    if (library_.Shown() == 0) thumbnails_->Update({}, {}, {});
    if (Content() != tiles_->Handle()) return;
    const ListPosition visible = tiles_->Visible();
    std::vector<PageKey> wanted;
    const auto add = [&](size_t from, size_t to) {
        for (size_t i = from; i < std::min(to, library_.Shown()); ++i)
            if (library_.At(i).status == FolderStatus::Ready) wanted.push_back({library_.At(i).id, library_.Representative(i)});
    };
    const size_t end = visible.first + visible.count;
    add(visible.first, end);
    add(end, end + visible.count);
    add(visible.first - std::min(visible.first, visible.count), visible.first);
    thumbnails_->Update(wanted, tiles_->PictureSize(), [this](PageKey page) { return preloader_->Find(page); });
}

void MainWindow::OnThumbnails()
{
    for (const uint64_t id : thumbnails_->TakeFinished())
        if (const std::optional<size_t> index = library_.IndexOf(id)) tiles_->Redraw(*index);
    PrepareNearPages(); // 使用量に数える
}

// 代表画像を、今のページに更新する(docs/spec.md 4.2)。
void MainWindow::RememberPosition()
{
    const std::optional<size_t> index = CurrentIndex();
    if (index && !listMode_ && state_.Pages()) library_.SetLastViewed(*index, state_.PageId());
    RecordView();
}

// 「見た」と数えたフォルダーの記録を、今の日時とページに更新する(docs/behavior.md 5.4)。
void MainWindow::RecordView()
{
    const std::optional<size_t> index = CurrentIndex();
    if (!viewed_ || !index || listMode_ || !state_.Pages()) return;
    records_.SetViewed(library_.At(*index).path, now_(), state_.PageId());
    recordsChanged_ = true;
    if (copies_) copies_->KeepViewing(library_.At(*index).path); // 開いたままめくっている間も、複製の期限を延ばす
}

// 閲覧中のフォルダーから離れる。RememberPosition の後に呼ぶ。
void MainWindow::EndView()
{
    if (viewTimer_) KillTimer(hwnd_, kViewTimer);
    viewTimer_ = viewed_ = forgotten_ = false;
}

// 履歴の画面を出し、選んだフォルダーを開く(docs/spec.md 5章)。
void MainWindow::OpenHistory()
{
    if (editing_ || (store_ && !stateLoaded_)) return; // 前の記録を、まだ読んでいない
    // 画面の処理の途中で、例外を通り抜けさせない
    const auto guarded = [this](auto action) {
        return [this, action](const auto&... arguments) {
            try {
                action(arguments...);
            } catch (const std::bad_alloc&) {
                OnOutOfMemory();
            }
        };
    };
    RememberPosition(); // 閲覧中のフォルダーの日時も、今のものにする
    const HistoryContext context{[this] { return History(); }, guarded([this](const std::vector<std::string>& paths) { RegisterFolders(paths, false); }),
                                 guarded([this](const std::vector<std::string>& paths) { ForgetFolders(paths); }), guarded([this] { ForgetAll(); }), confirmClear_};
    std::optional<std::string> path;
    {
        const FlagScope showing(editing_);
        path = showHistory_(hwnd_, context);
    }
    if (!path || !hwnd_) return; // 後者は、画面を出している間に終了した
    const bool listed = library_.Find(*path).has_value();
    if (!listed) RegisterFolders({*path}, true);
    if (const std::optional<size_t> index = library_.Find(*path)) ShowFolder(*index, listed);
}

std::vector<HistoryEntry> MainWindow::History() const
{
    std::vector<std::string> keys;
    keys.reserve(library_.Count());
    for (size_t i = 0; i < library_.Count(); ++i) keys.push_back(library_.At(i).key);
    std::ranges::sort(keys);
    std::vector<HistoryEntry> entries;
    for (FolderRecord& record : records_.History(now_(), settings_.historyDays)) {
        const bool listed = std::ranges::binary_search(keys, PathKey(record.path));
        entries.push_back({std::move(record.path), record.viewedAt, listed});
    }
    return entries;
}

// 履歴のフォルダーを、最後に見た位置のまま一覧に加える。起動時と同じく、保存場所は裏で確かめる。
void MainWindow::RegisterFolders(const std::vector<std::string>& paths, bool urgent)
{
    uint64_t first = 0;
    for (const std::string& path : paths) {
        if (library_.Find(path)) continue;
        const FolderRecord* record = records_.Find(PathKey(path));
        const size_t index = AddFolder(path, record ? record->lastViewed : std::string());
        try {
            reloads_.Add(Describe(index), urgent, false);
        } catch (...) { // 確かめられないまま、一覧に残さない
            library_.Remove(index);
            throw;
        }
        SaveSoon(); // 途中で止まっても、加えた分は保存する
        if (!first) first = library_.At(index).id;
        ShowCopy(index);
    }
    if (!first) return;
    if (listMode_) {
        ArrangeFolders();
        RefreshTiles(TileOf(first));
    }
    StartChecks();
    SaveState();
    UpdateBar();
    Replan();
}

void MainWindow::ForgetFolders(const std::vector<std::string>& paths)
{
    std::vector<std::string> keys;
    keys.reserve(paths.size());
    for (const std::string& path : paths) keys.push_back(PathKey(path));
    const std::optional<size_t> index = CurrentIndex(); // ここから先の削除は、途中で失敗しない
    const bool viewing = index && !listMode_ && std::ranges::find(keys, library_.At(*index).key) != keys.end();
    for (const std::string& key : keys) records_.Remove(key);
    OnForgotten(viewing);
}

void MainWindow::ForgetAll()
{
    records_.Clear();
    if (store_) store_->RemoveDamagedRecords(); // 消したはずの履歴を、控えに残さない
    OnForgotten(!listMode_);
}

void MainWindow::OnForgotten(bool viewing)
{
    recordsChanged_ = true;
    SaveSoon(); // 途中で止まっても、消したことは保存する
    if (viewing) {
        EndView(); // 離れるときの更新で、復活させない
        forgotten_ = true;
    }
    if (listMode_ && library_.Count() > 0 && (settings_.order != FolderOrder::Manual || filter_.viewed != ViewedFilter::Any)) RearrangeTiles();
    SaveState();
}

// 保存日数を過ぎた履歴を消す。一覧にあるフォルダーの分は、並べ替えに使うので残す。
void MainWindow::ExpireHistory()
{
    std::vector<std::string> keys;
    keys.reserve(library_.Count());
    for (size_t i = 0; i < library_.Count(); ++i) keys.push_back(library_.At(i).key);
    std::ranges::sort(keys);
    if (records_.RemoveExpired(now_(), settings_.historyDays, [&keys](const std::string& key) { return std::ranges::binary_search(keys, key); }) == 0) return;
    recordsChanged_ = true;
    SaveSoon();
}

void MainWindow::ArrangeFolders()
{
    library_.Arrange(settings_.order, [this](const FolderEntry& entry) { return records_.ViewedAt(entry.key); }, [this](const FolderEntry& entry) {
        return Matches(entry) || (!listMode_ && entry.id == current_); // 閲覧中のものは、一覧に戻るまで隠さない
    });
}

bool MainWindow::Matches(const FolderEntry& entry) const
{
    return filter_.Empty() || filter_.Matches(records_.Rating(entry.key), records_.ViewedAt(entry.key), filterSince_);
}

// 日付が変わっても、見ている途中では並びを変えないように、一覧に戻ったときと条件を選んだときだけ呼ぶ
void MainWindow::RenewFilterDate() { filterSince_ = filter_.UsesDays() ? LocalDaysStart(now_(), filter_.days) : 0; }

// 並び順か絞り込みが変わった。選んでいたフォルダーが見えていれば、選んだままにする
void MainWindow::RearrangeTiles()
{
    const uint64_t selected = library_.Shown() > 0 ? library_.At(tiles_->Selected()).id : 0;
    ArrangeFolders();
    RefreshTiles(TileOf(selected), true);
    Replan();
}

// 見えているタイルの位置。なければ先頭
size_t MainWindow::TileOf(uint64_t id) const
{
    const std::optional<size_t> index = library_.IndexOf(id);
    return index && *index < library_.Shown() ? *index : 0;
}

// 一覧に加え、その位置を返す。絞り込みに当てはまらなければ、加えたものが見えるように解除する(docs/behavior.md 5.5)
size_t MainWindow::AddFolder(const std::string& path, const std::string& lastViewed)
{
    const size_t count = library_.Count(), index = library_.Add(path, lastViewed);
    if (library_.Count() == count || Matches(library_.At(index))) return index;
    const uint64_t id = library_.At(index).id;
    ClearFilter();
    return *library_.IndexOf(id);
}

// 一覧モードでは、この後で RefreshTiles を呼ぶ
void MainWindow::ClearFilter()
{
    filter_ = {};
    ArrangeFolders();
}

void MainWindow::SetFilter(const FolderFilter& filter)
{
    if (!listMode_ || (filter.Empty() && filter_.Empty()) || (store_ && !stateLoaded_)) return; // 前の記録を、まだ読んでいない
    orderLocked_ = false;
    filter_ = filter;
    RenewFilterDate(); // 同じ条件でも、日付が変わっていれば結果が変わる
    RearrangeTiles();
}

void MainWindow::ChooseFilter()
{
    if (editing_ || !listMode_ || library_.Count() == 0 || (store_ && !stateLoaded_)) return;
    std::vector<std::pair<int, uint64_t>> folders; // 評価と最終閲覧日時
    folders.reserve(library_.Count());
    FilterContext context{filter_, {}, [&](const FolderFilter& filter) {
        const uint64_t since = filter.UsesDays() ? LocalDaysStart(now_(), filter.days) : 0;
        return static_cast<size_t>(std::ranges::count_if(folders, [&](const auto& folder) { return filter.Matches(folder.first, folder.second, since); }));
    }};
    for (size_t i = 0; i < library_.Count(); ++i) {
        const std::string& key = library_.At(i).key;
        folders.emplace_back(records_.Rating(key), records_.ViewedAt(key));
        ++context.counts[static_cast<size_t>(folders.back().first)];
    }
    std::optional<FolderFilter> chosen;
    {
        const FlagScope showing(editing_);
        chosen = chooseFilter_(hwnd_, context);
    }
    if (chosen && hwnd_) SetFilter(*chosen); // 後者は、画面を出している間に終了した
}

// 評価を選び、一覧にないフォルダーをまとめて加える(docs/spec.md 5.1)。
void MainWindow::AddRated()
{
    if (editing_ || !listMode_ || (store_ && !stateLoaded_)) return;
    std::vector<std::string> keys;
    keys.reserve(library_.Count());
    for (size_t i = 0; i < library_.Count(); ++i) keys.push_back(library_.At(i).key);
    std::ranges::sort(keys);
    std::vector<FolderRecord> rated = records_.Rated();
    std::erase_if(rated, [&keys](const FolderRecord& record) { return std::ranges::binary_search(keys, PathKey(record.path)); });
    RatingsContext context;
    for (const FolderRecord& record : rated) ++context.counts[static_cast<size_t>(record.rating)];
    std::optional<RatingSet> chosen;
    {
        const FlagScope showing(editing_);
        chosen = chooseRatings_(hwnd_, context);
    }
    if (!chosen || !hwnd_) return;
    std::vector<std::string> paths;
    for (FolderRecord& record : rated)
        if (chosen->Contains(record.rating)) paths.push_back(std::move(record.path));
    std::ranges::sort(paths, [](const std::string& a, const std::string& b) { return CompareNatural(a, b) < 0; });
    RegisterFolders(paths, false);
}

std::vector<size_t> MainWindow::Targets() const
{
    if (listMode_) return library_.Shown() > 0 ? tiles_->SelectedAll() : std::vector<size_t>();
    const std::optional<size_t> index = CurrentIndex();
    return index ? std::vector{*index} : std::vector<size_t>();
}

void MainWindow::Rate(int rating)
{
    if (editing_ || (store_ && !stateLoaded_)) return; // 前の記録を、まだ読んでいない
    const std::vector<size_t> indices = Targets();
    if (indices.empty()) return;
    const bool changed = records_.Rating(library_.At(indices.front()).key) != rating;
    recordsChanged_ = true;
    SaveSoon(); // 途中で止まっても、付けた分は保存する
    std::vector<std::pair<std::string, int>> ratings;
    for (const size_t index : indices) {
        records_.SetRating(library_.At(index).path, rating);
        ratings.emplace_back(library_.At(index).key, rating);
    }
    if (copies_) copies_->SetRatings(ratings);
    if (!listMode_) {
        UpdateTitle();
        if (changed) { // 全画面では、タイトルが見えない
            view_->SetNote(rating ? FormatText(IDS_RATING_SHORT, {std::to_wstring(rating)}) : LoadText(IDS_NOT_RATED));
            SetTimer(hwnd_, kRatingTimer, kRatingShownMs, nullptr);
        }
    } else if (filter_.ratings.Empty()) {
        for (const size_t index : indices) tiles_->Redraw(index);
    } else { // 当てはまらなくなったものは隠し、一覧から外したときと同じ位置を選ぶ
        ArrangeFolders();
        RefreshTiles(indices.back() + 1 - indices.size(), true);
        Replan();
    }
}

void MainWindow::HideRating()
{
    KillTimer(hwnd_, kRatingTimer);
    view_->SetNote({});
}

// 評価を付けたすべてのフォルダーを、CSV に書き出す(docs/behavior.md 5.6)。保存先は応答しないことがあるので、裏で書く。
void MainWindow::ExportRatings()
{
    if (editing_ || !listMode_ || export_ == ExportState::Running || (store_ && !stateLoaded_)) return;
    std::optional<std::wstring> path;
    {
        const FlagScope showing(editing_);
        path = pickCsvFile_(hwnd_);
    }
    if (!path || !hwnd_) return; // 後者は、画面を出している間に終了した
    std::vector<FolderRecord> rated = records_.Rated();
    std::ranges::sort(rated, [](const FolderRecord& a, const FolderRecord& b) { return CompareNatural(a.path, b.path) < 0; });
    const uint64_t id = ++exportId_;
    EndExport(ExportState::Running);
    exportCount_ = rated.size();
    try {
        background_.Submit({2, L"export", false, [box = exportBox_, write = exportFile_, owner = hwnd_, id, path = std::move(*path), text = FormatRatingCsv(rated)](const std::stop_token& stop) {
            DWORD code = ERROR_NOT_ENOUGH_MEMORY;
            try {
                code = write(path, text, stop);
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0);
            }
            {
                const std::scoped_lock lock(box->mutex);
                if (!box->result || box->result->first < id) box->result = {id, code};
            }
            if (!PostMessageW(owner, kExportedMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 終了した
        }});
    } catch (const std::exception& e) { // メモリかスレッドが足りない
        LogFailure(e.what(), 0);
        EndExport(ExportState::Failed);
    }
}

void MainWindow::OnExported()
{
    std::optional<std::pair<uint64_t, DWORD>> result;
    {
        const std::scoped_lock lock(exportBox_->mutex);
        result.swap(exportBox_->result);
    }
    if (result && result->first == exportId_ && export_ == ExportState::Running) EndExport(result->second == ERROR_SUCCESS ? ExportState::Done : ExportState::Failed);
}

// 書き出しの状態を変えて、知らせる。None なら中止する
void MainWindow::EndExport(ExportState state)
{
    if (state == ExportState::None) {
        background_.Cancel(2);
        ++exportId_; // 後から届く結果は使わない
    }
    export_ = state;
    exportShown_ = false;
    KillTimer(hwnd_, kExportTimer);
    if (state == ExportState::Running || state == ExportState::Done) SetTimer(hwnd_, kExportTimer, state == ExportState::Done ? kExportedMs : kNoticeDelayMs, nullptr);
    UpdateNotice();
}

// 新しい版があるかを確かめる(docs/spec.md 9.3)。配布元は応答しないことがあるので、裏で読む。
void MainWindow::CheckUpdate()
{
    if (!findVersion_ || update_.status == UpdateStatus::Checking || update_.opening) return;
    update_.status = UpdateStatus::Checking;
    try {
        background_.Submit({4, L"update", false, [box = updateBox_, find = findVersion_, owner = hwnd_](const std::stop_token&) {
            std::optional<AppVersion> found;
            try {
                found = find();
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0);
            }
            {
                const std::scoped_lock lock(box->mutex);
                box->found = found;
            }
            if (!PostMessageW(owner, kUpdateMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 終了した
        }});
    } catch (const std::exception& e) { // メモリかスレッドが足りない
        LogFailure(e.what(), 0);
        update_.status = UpdateStatus::Unreachable;
    }
}

// 更新の画面を開く。入れ替えは Windows に任せる。
void MainWindow::StartUpdate()
{
    if (!openUpdate_ || update_.status != UpdateStatus::Available || update_.opening) return;
    LogEvent("update: opening the installer for " + FormatVersion(update_.latest));
    update_.opening = true;
    update_.openFailed = false;
    try {
        background_.Submit({4, L"update", false, [box = updateBox_, open = openUpdate_, owner = hwnd_](const std::stop_token&) {
            bool opened = false;
            try {
                opened = open();
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0);
            }
            {
                const std::scoped_lock lock(box->mutex);
                box->opened = opened;
            }
            if (!PostMessageW(owner, kUpdateMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 終了した
        }});
    } catch (const std::exception& e) {
        LogFailure(e.what(), 0);
        update_.opening = false;
        update_.openFailed = true;
    }
    UpdateNotice();
}

void MainWindow::OnUpdate()
{
    std::optional<std::optional<AppVersion>> found;
    std::optional<bool> opened;
    {
        const std::scoped_lock lock(updateBox_->mutex);
        found.swap(updateBox_->found);
        opened.swap(updateBox_->opened);
    }
    if (found) {
        update_ = AfterCheck(update_, ParseVersion(versionText_).value_or(AppVersion{}), *found);
        LogEvent(update_.status == UpdateStatus::Available ? "update: " + FormatVersion(update_.latest) + " is available" : update_.status == UpdateStatus::Latest ? "update: none" : "update: could not check");
    }
    if (opened) {
        update_.opening = false;
        update_.openFailed = !*opened;
        if (*opened) update_.postponed = true; // 更新の画面で取り消したら、「後で」と同じに扱う
    }
    UpdateNotice();
}

// 読めない画像にも付けられる。読み込み中は、まだ見ていない画像に付けないよう、何もしない
bool MainWindow::CanMark() const
{
    const Screen screen = state_.CurrentScreen();
    return !listMode_ && CurrentIndex() && state_.Pages() && (screen == Screen::Page || screen == Screen::Error) && !DeletionBusy() && (!store_ || stateLoaded_) &&
           !(*state_.Pages())[state_.Position().Index()].pdfPage; // 1ページのつもりで、PDF 全体を消さないように
}

// 対象のフォルダーに、消すか外すことのできる印があるか
bool MainWindow::HasMarks() const
{
    if (DeletionBusy() || (store_ && !stateLoaded_)) return false;
    return std::ranges::any_of(Targets(), [this](size_t index) { return !records_.Marks(library_.At(index).key).empty(); });
}

// 印を付けたら、続けて選べるように次の画像へ進む。外したときと、最後の画像では留まる。
// 消している間は変えない。確認画面に示した数と、消すものを一致させるため
void MainWindow::ToggleMark()
{
    if (editing_ || !CanMark()) return;
    const FolderEntry& entry = library_.At(*CurrentIndex());
    const PageInfo& page = (*state_.Pages())[state_.Position().Index()];
    if (page.link && !records_.Marked(entry.key, page.name)) {
        SetDeletionState(DeletionState::LinkRefused);
        return;
    }
    records_.ToggleMark(entry.path, {page.name, page.bytes, page.modified});
    recordsChanged_ = true;
    UpdateMark();
    SaveSoon();
    if (records_.Marked(entry.key, page.name) && state_.Position().CanMoveForward()) AfterMove(state_.MoveBy(1));
}

void MainWindow::UpdateMark()
{
    const std::optional<size_t> index = CurrentIndex();
    const Screen screen = state_.CurrentScreen();
    const bool marked = !listMode_ && index && state_.Pages() && (screen == Screen::Page || screen == Screen::Error) && records_.Marked(library_.At(*index).key, state_.PageName());
    view_->SetMark(marked ? LoadText(IDS_MARKED) : std::wstring());
}

// 表示中か、一覧で選んでいるフォルダーの印を、すべて外す。2件以上なら、件数を示して確認する(docs/spec.md 3.6)。
void MainWindow::ClearMarks()
{
    if (editing_ || !HasMarks()) return;
    std::vector<uint64_t> ids; // 確認の画面を出している間に、並びが変わることがある
    size_t count = 0;
    for (const size_t index : Targets()) {
        ids.push_back(library_.At(index).id);
        count += records_.Marks(library_.At(index).key).size();
    }
    if (count > 1) {
        const FlagScope asking(editing_);
        const bool agreed = confirmClearMarks_ ? confirmClearMarks_(hwnd_, count)
                                               : Confirm(hwnd_, LoadText(IDS_APP_NAME), FormatText(IDS_CLEAR_MARKS_CONFIRM, {ToWide(FormatCount(count))}),
                                                         LoadText(IDS_CLEAR_MARKS_DETAIL), LoadText(IDS_CLEAR_MARKS_CLEAR));
        if (!agreed || !hwnd_) return; // 後者は、画面を出している間に終了した
    }
    std::ranges::sort(ids);
    for (size_t i = 0; i < library_.Count(); ++i) {
        if (!std::ranges::binary_search(ids, library_.At(i).id) || records_.ClearMarks(library_.At(i).key) == 0) continue;
        if (listMode_) tiles_->Redraw(i);
    }
    recordsChanged_ = true;
    UpdateMark();
    SaveSoon();
}

// 印を付けた画像を、確認してから消す(docs/behavior.md 10章)。保存場所は応答しないことがあるので、裏で確かめ、裏で消す。
void MainWindow::DeleteMarked()
{
    if (editing_ || !HasMarks()) return;
    const auto job = std::make_shared<DeletionJob>();
    for (const size_t index : Targets()) {
        const FolderEntry& entry = library_.At(index);
        const std::vector<FileMark>& marks = records_.Marks(entry.key);
        if (marks.empty()) continue;
        job->paths.push_back(entry.path);
        job->marks.push_back(marks);
    }
    try {
        DeletionJob::Start(background_, ++lastDeletion_, hwnd_, job, [plan = planDeletion_](DeletionJob& work, const std::stop_token& stop) {
            for (size_t i = 0; i < work.paths.size() && !stop.stop_requested(); ++i) work.plans.push_back(plan(ToWide(work.paths[i]), work.marks[i], stop));
        });
        deletion_ = job;
        SetDeletionState(DeletionState::Checking);
    } catch (const std::system_error& e) { // スレッドが足りない
        LogFailure(e.what(), 0);
        deletionText_ = LoadText(IDS_DELETE_ABORTED);
        SetDeletionState(DeletionState::Finished, true);
    }
}

// trouble なら、知らせを長めに残す
void MainWindow::SetDeletionState(DeletionState state, bool trouble)
{
    if (state == DeletionState::None && deletionState_ == DeletionState::None) return;
    const bool running = state == DeletionState::Checking || state == DeletionState::Running;
    deletionState_ = state;
    deletionShown_ = !running;
    KillTimer(hwnd_, kDeletionTimer);
    if (running || state == DeletionState::Stopping) SetTimer(hwnd_, kDeletionTimer, kDeletionIntervalMs, nullptr);
    else if (state == DeletionState::Finished || state == DeletionState::LinkRefused) SetTimer(hwnd_, kDeletionTimer, trouble ? kDeletionTroubleMs : kDeletedMs, nullptr);
    UpdateNotice();
}

// 確かめ終えたか、消し終えた。
void MainWindow::OnDeletion()
{
    if (!deletion_ || !deletion_->finished) return;
    if (deletionState_ == DeletionState::Running || deletionState_ == DeletionState::Stopping) {
        FinishDeletion();
    } else if (deletionState_ == DeletionState::Checking) {
        GUITHREADINFO info{sizeof info};
        const bool busy = GetGUIThreadInfo(GetCurrentThreadId(), &info) && (info.flags & (GUI_INMENUMODE | GUI_INMOVESIZE));
        if (editing_ || exiting_ || busy) return; // ほかの画面かメニューを閉じるまで待つ。次のタイマーで確かめ直す
        ConfirmDeletion();
    }
}

void MainWindow::ConfirmDeletion()
{
    const std::shared_ptr<DeletionJob> job = deletion_;
    const DeletionSummary summary = Summarize(job->plans);
    if (summary.Count() == 0 || job->aborted) {
        FinishDeletion();
        return;
    }
    tiles_->CancelDrag();
    SetDeletionState(DeletionState::Asking);
    {
        const FlagScope asking(editing_);
        const bool agreed = confirmDelete_ ? confirmDelete_(hwnd_, summary) : AskToDelete(hwnd_, summary);
        if (!hwnd_) return; // 画面を出している間に終了した
        if (!agreed) {
            deletion_.reset();
            SetDeletionState(DeletionState::None);
            return;
        }
    }
    job->total = summary.Count();
    try {
        job->results.reserve(job->plans.size());
        DeletionJob::Start(background_, ++lastDeletion_, hwnd_, job, [remove = deleteFiles_](DeletionJob& work, const std::stop_token& stop) {
            for (size_t i = 0; i < work.plans.size() && !stop.stop_requested(); ++i)
                work.results.push_back(remove(ToWide(work.paths[i]), work.plans[i].targets, work.plans[i].method, [&work] { ++work.done; }, stop));
        });
        SetDeletionState(DeletionState::Running);
    } catch (const std::system_error& e) { // スレッドが足りない。まだ何も消していない
        LogFailure(e.what(), 0);
        job->aborted = true;
        FinishDeletion();
    }
}

// 消した画像を一覧と先読みから外し、結果を知らせる。
void MainWindow::FinishDeletion()
{
    const std::shared_ptr<DeletionJob> job = std::exchange(deletion_, nullptr);
    size_t deleted = 0, changed = 0, failed = 0;
    LoadError reason = LoadError::None;
    bool stopped = deletionState_ == DeletionState::Stopping && job->results.size() < job->plans.size();
    recordsChanged_ = true;
    for (size_t i = 0; i < job->plans.size(); ++i) {
        const DeletionPlan& plan = job->plans[i];
        const DeletionResult result = i < job->results.size() ? job->results[i] : DeletionResult{};
        const std::string key = PathKey(job->paths[i]);
        for (const std::vector<std::string>* names : {&plan.changed, &plan.missing, &result.deleted, &result.changed, &result.missing}) records_.RemoveMarks(key, *names);
        deleted += result.deleted.size();
        changed += plan.changed.size() + result.changed.size();
        failed += result.failed;
        if (reason == LoadError::None) reason = result.reason;
        stopped |= result.stopped;
        ApplyDeletion(job->paths[i], plan, result.deleted);
        if (const std::optional<size_t> index = library_.Find(job->paths[i])) {
            tiles_->Redraw(*index);
            if (job->aborted && library_.At(*index).status == FolderStatus::Ready) Check(*index, false, false); // どこまで消したか分からない
        }
    }
    UpdateMark();
    SaveState();

    const DeletionSummary summary = Summarize(job->plans);
    std::vector<std::wstring> lines;
    if (deleted) lines.push_back(CountText(IDS_DELETED, deleted));
    if (changed) lines.push_back(CountText(IDS_DELETE_CHANGED, changed));
    if (failed) lines.push_back(CountText(IDS_DELETE_FAILED, failed, reason));
    if (summary.unreachable) lines.push_back(CountText(IDS_DELETE_UNREACHABLE, summary.unreachable, summary.error));
    if (stopped) lines.push_back(LoadText(IDS_DELETE_STOPPED));
    if (job->aborted) lines.push_back(LoadText(IDS_DELETE_ABORTED));
    if (lines.empty()) lines.push_back(LoadText(IDS_DELETE_NONE)); // 印を付けた画像は、もうない
    deletionText_.clear();
    for (const std::wstring& line : lines) deletionText_ += (deletionText_.empty() ? L"" : L"。") + line;
    SetDeletionState(DeletionState::Finished, changed || failed || summary.unreachable || job->aborted);
}

void MainWindow::ApplyDeletion(const std::string& path, const DeletionPlan& plan, const std::vector<std::string>& deleted)
{
    if (deleted.empty()) return;
    const std::optional<size_t> index = library_.Find(path);
    const bool ready = index && library_.At(*index).status == FolderStatus::Ready;
    const PageList& before = ready && !library_.At(*index).fromCopy ? library_.At(*index).pages : plan.pages;
    const auto pages = std::make_shared<const std::vector<PageInfo>>(WithoutPages(*before, deleted));
    if (copies_) copies_->ReplaceListing(path, pages);
    if (!index) return;
    const uint64_t id = library_.At(*index).id;
    if (reloads_.Active(id)) { // 消す前に読み始めた一覧で、元に戻さない
        const bool shown = reloads_.Shown(id);
        reloads_.Cancel(id);
        loader_->CancelFolder(id);
        Check(*index, false, shown);
    }
    if (!ready) return;
    const bool viewing = id == current_ && !listMode_ && state_.Pages();
    if (pages->empty()) SetFolderPages(*index, LoadError::NoImages, nullptr, 1);
    else ApplyChanges(*index, pages, plan.readConcurrency, viewing ? PageAfterRemoval(*state_.Pages(), state_.Position().Index(), deleted) : std::string());
}

// 確かめている間なら、すぐにやめる。消している間は、消した分を反映するために、終わるのを待つ。
void MainWindow::CancelDeletion()
{
    background_.Cancel(3);
    if (deletionState_ == DeletionState::Running) {
        SetDeletionState(DeletionState::Stopping);
    } else if (deletionState_ == DeletionState::Checking) {
        deletion_.reset();
        SetDeletionState(DeletionState::None);
    }
}

// 最後に見た位置を消し、代表画像を最初のページにする(docs/spec.md 4.4)。
void MainWindow::ResetPositions(const std::vector<size_t>& indices)
{
    if (indices.empty() || (store_ && !stateLoaded_)) return; // 前の記録を、まだ読んでいない
    recordsChanged_ = true;
    SaveSoon(); // 途中で止まっても、戻した分は保存する
    for (const size_t index : indices) {
        records_.ResetPosition(library_.At(index).key); // 履歴から開き直したときも、先頭にする
        library_.SetLastViewed(index, {});
        tiles_->Redraw(index);
    }
    UpdateThumbnails();
    Replan();
}

void MainWindow::ResetAllPositions()
{
    if (editing_ || !listMode_ || library_.Count() == 0 || (store_ && !stateLoaded_)) return;
    std::vector<uint64_t> ids; // 確認の画面を出している間に、並びが変わることがある
    ids.reserve(library_.Count());
    for (size_t i = 0; i < library_.Count(); ++i) ids.push_back(library_.At(i).id);
    const size_t hidden = library_.Count() - library_.Shown();
    {
        const FlagScope asking(editing_);
        std::wstring detail = LoadText(IDS_RESET_CONFIRM_DETAIL);
        if (hidden) detail = FormatText(IDS_RESET_CONFIRM_HIDDEN, {detail, std::to_wstring(hidden)});
        const bool agreed = confirmReset_ ? confirmReset_(hwnd_, ids.size(), hidden)
                                          : Confirm(hwnd_, LoadText(IDS_APP_NAME), FormatText(IDS_RESET_CONFIRM, {std::to_wstring(ids.size())}), detail,
                                                    LoadText(IDS_RESET_CONFIRM_RESET));
        if (!agreed || !hwnd_) return; // 後者は、画面を出している間に終了した
    }
    std::ranges::sort(ids);
    std::vector<size_t> now;
    now.reserve(ids.size());
    for (size_t i = 0; i < library_.Count(); ++i)
        if (std::ranges::binary_search(ids, library_.At(i).id)) now.push_back(i);
    ResetPositions(now);
}

// 閲覧中のフォルダーの名前と評価
void MainWindow::UpdateTitle()
{
    const std::optional<size_t> index = CurrentIndex();
    if (!index) return;
    std::wstring name = FolderName(ToWide(library_.At(*index).path));
    if (const int rating = records_.Rating(library_.At(*index).key)) {
        const std::wstring star = LoadText(IDS_STAR);
        std::wstring stars;
        for (int i = 0; i < rating; ++i) stars += star;
        name = FormatText(IDS_RATED_TITLE, {name, stars});
    }
    SetWindowTextW(hwnd_, (name + L" - " + LoadText(IDS_APP_NAME)).c_str());
}

UniqueMenu MainWindow::MakeRateMenu(const std::vector<size_t>& indices) const
{
    UniqueMenu menu = MakeMenu({{IDC_RATE_5, IDS_MENU_RATE_5}, {IDC_RATE_5 - 1, IDS_MENU_RATE_4}, {IDC_RATE_5 - 2, IDS_MENU_RATE_3},
                                {IDC_RATE_5 - 3, IDS_MENU_RATE_2}, {IDC_RATE_5 - 4, IDS_MENU_RATE_1}, {IDC_RATE_NONE, IDS_MENU_RATE_NONE}});
    if (!menu || indices.empty()) return menu;
    const int rating = records_.Rating(library_.At(indices.front()).key);
    const bool same = std::ranges::all_of(indices, [&](size_t index) { return records_.Rating(library_.At(index).key) == rating; });
    if (same) CheckMenuRadioItem(menu.Get(), IDC_RATE_NONE, IDC_RATE_5, static_cast<UINT>(IDC_RATE_NONE + rating), MF_BYCOMMAND);
    return menu;
}

void MainWindow::SetOrder(FolderOrder order)
{
    if (!listMode_ || (store_ && !stateLoaded_)) return; // 前の設定を、まだ読んでいない
    orderLocked_ = false;
    if (order != settings_.order) {
        settings_.order = order;
        LogEvent("settings changed: " + OneLine(FormatSettings(settings_)));
        if (store_) store_->SaveSettings(settings_);
        RearrangeTiles();
    }
    UpdateNotice();
}

UniqueMenu MainWindow::MakeOrderMenu() const
{
    UniqueMenu menu = MakeMenu({{IDC_ORDER_MANUAL, IDS_ORDER_MANUAL}, {IDC_ORDER_NEWEST, IDS_ORDER_NEWEST}, {IDC_ORDER_OLDEST, IDS_ORDER_OLDEST}});
    if (menu) CheckMenuRadioItem(menu.Get(), IDC_ORDER_MANUAL, IDC_ORDER_OLDEST, IDC_ORDER_MANUAL + static_cast<UINT>(settings_.order), MF_BYCOMMAND);
    return menu;
}

void MainWindow::ShowOrderMenu()
{
    if (!listMode_) return;
    const UniqueMenu menu = MakeOrderMenu();
    if (menu) { // タイルで埋まっていて、余白のメニューを出しにくいときのため
        AppendMenuW(menu.Get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu.Get(), MF_STRING, IDC_FILTER, LoadText(IDS_MENU_FILTER).c_str());
    }
    TPMPARAMS around{sizeof around, bar_->ButtonRect(IDC_ORDER)};
    // 選ぶと、WM_COMMAND が届く
    if (menu && !TrackPopupMenuEx(menu.Get(), TPM_LEFTALIGN | TPM_BOTTOMALIGN | TPM_VERTICAL, around.rcExclude.left, around.rcExclude.top, hwnd_, &around))
        LogFailure("TrackPopupMenuEx", GetLastError());
}

// 画像、タイル、一覧の余白のメニュー(docs/spec.md 2.4)。キーボードで開くと、position は -1
void MainWindow::OnContextMenu(HWND from, LPARAM position)
{
    const bool byKey = position == -1;
    if (!byKey && from != view_->Handle() && from != tiles_->Handle()) return; // 下部バーと帯にはない。from は、直接の子ウィンドウになる
    tiles_->CancelDrag();
    const MenuItem fullscreen{IDC_FULLSCREEN, beforeFullscreen_ ? UINT{IDS_MENU_EXIT_FULLSCREEN} : UINT{IDS_MENU_FULLSCREEN}},
        settings{IDC_SETTINGS, IDS_MENU_SETTINGS, !store_ || stateLoaded_};
    POINT at{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    if (byKey) {
        RECT client{};
        GetClientRect(Content(), &client);
        at = {client.right / 2, client.bottom / 2};
        ClientToScreen(Content(), &at);
    }
    UniqueMenu menu;
    if (!listMode_) {
        const Navigator& page = state_.Position();
        const Zoom& zoom = view_->ZoomState();
        const bool image = state_.CurrentScreen() == Screen::Page;
        menu = MakeMenu({{IDC_PREVIOUS, IDS_MENU_PREVIOUS, page.CanMoveBack()}, {IDC_NEXT, IDS_MENU_NEXT, page.CanMoveForward()},
                         {IDC_FIRST, IDS_MENU_FIRST, page.CanMoveBack()}, {IDC_LAST, IDS_MENU_LAST, page.CanMoveForward()}, {0},
                         {IDC_PREVIOUS_FOLDER, IDS_MENU_PREVIOUS_FOLDER, NextFolder(-1).has_value()}, {IDC_NEXT_FOLDER, IDS_MENU_NEXT_FOLDER, NextFolder(1).has_value()}, {0},
                         {IDC_ZOOM_IN, IDS_MENU_ZOOM_IN, image && zoom.CanZoomIn()}, {IDC_ZOOM_OUT, IDS_MENU_ZOOM_OUT, image && zoom.CanZoomOut()},
                         {IDC_STRETCH, IDS_MENU_STRETCH, CurrentIndex().has_value() && (!store_ || stateLoaded_)},
                         {IDC_MARK, IDS_MENU_MARK, CanMark()}, {IDC_DELETE_MARKED, IDS_MENU_DELETE_MARKED, HasMarks()}, {IDC_CLEAR_MARKS, IDS_MENU_CLEAR_MARKS, HasMarks()}, {0},
                         {IDC_RELOAD, IDS_MENU_RELOAD, CurrentIndex().has_value()}, fullscreen, {IDC_LIST, IDS_MENU_LIST}, settings});
        if (menu && Stretched()) CheckMenuItem(menu.Get(), IDC_STRETCH, MF_BYCOMMAND | MF_CHECKED);
        const std::optional<size_t> index = CurrentIndex();
        if (menu && !view_->Mark().empty()) CheckMenuItem(menu.Get(), IDC_MARK, MF_BYCOMMAND | MF_CHECKED);
        InsertSubmenu(menu, 11, MakeRateMenu(index ? std::vector{*index} : std::vector<size_t>()), IDS_MENU_RATE, index && (!store_ || stateLoaded_));
    } else if (library_.Shown() > 0 && (byKey ? !tiles_->SelectedAll().empty() : tiles_->SelectAt(at).has_value())) {
        if (byKey) at = tiles_->MenuPosition();
        menu = MakeMenu({{IDC_OPEN_TILE, IDS_MENU_OPEN_TILE, tiles_->SelectedAll().size() == 1}, {IDC_RESET_TILES, IDS_MENU_RESET, !store_ || stateLoaded_}, {IDC_DELETE_MARKED, IDS_MENU_DELETE_MARKED, HasMarks()}, {IDC_CLEAR_MARKS, IDS_MENU_CLEAR_MARKS, HasMarks()}, {0}, {IDC_RELOAD, IDS_MENU_RELOAD}, {IDC_REMOVE_TILES, IDS_MENU_REMOVE_TILES}});
        if (menu) SetMenuDefaultItem(menu.Get(), IDC_OPEN_TILE, FALSE);
        InsertSubmenu(menu, 1, MakeRateMenu(tiles_->SelectedAll()), IDS_MENU_RATE, !store_ || stateLoaded_);
    } else {
        const bool loaded = !store_ || stateLoaded_;
        menu = MakeMenu({{IDC_OPEN, IDS_MENU_OPEN}, {IDC_ADD_RATED, IDS_MENU_ADD_RATED, loaded}, {0}, {IDC_FILTER, IDS_MENU_FILTER, loaded && library_.Count() > 0}, {IDC_RELOAD_ALL, IDS_MENU_RELOAD_ALL, library_.Count() > 0},
                         {IDC_RESET_ALL, IDS_MENU_RESET_ALL, loaded && library_.Count() > 0},
                         {IDC_EXPORT_RATINGS, IDS_MENU_EXPORT, loaded && export_ != ExportState::Running && !records_.Rated().empty()}, {0}, fullscreen, settings});
        InsertSubmenu(menu, 3, MakeOrderMenu(), IDS_MENU_ORDER);
    }
    // 選ぶと、WM_COMMAND が届く
    if (menu && !TrackPopupMenuEx(menu.Get(), TPM_RIGHTBUTTON, at.x, at.y, hwnd_, nullptr)) LogFailure("TrackPopupMenuEx", GetLastError());
}

// 手動の順でないか、絞り込んでいれば、理由を帯に出す。
bool MainWindow::CanMoveTiles()
{
    if (settings_.order == FolderOrder::Manual && filter_.Empty()) return true;
    orderLocked_ = SetTimer(hwnd_, kOrderLockedTimer, kOrderLockedMs, nullptr) != 0;
    UpdateNotice();
    return false;
}

std::wstring MainWindow::TileTip(size_t index) const
{
    if (index >= library_.Count()) return {};
    const FolderEntry& entry = library_.At(index);
    const uint64_t viewedAt = records_.ViewedAt(entry.key);
    return ToWide(entry.path) + L"\r\n" + FormatText(IDS_LAST_VIEWED, {viewedAt ? LocalDateTime(viewedAt) : LoadText(IDS_NEVER_VIEWED)});
}

void MainWindow::OnStateLoaded()
{
    if (std::optional<std::vector<FolderRecord>> records = store_ ? store_->TakeRecords() : std::nullopt) {
        records_.Merge(std::move(*records));
        std::vector<std::pair<std::string, int>> ratings;
        for (const FolderRecord& record : records_.Rated()) ratings.emplace_back(PathKey(record.path), record.rating);
        if (copies_) copies_->SetRatings(ratings); // 設定を渡すと複製を消し始めるので、その前に伝える
    }
    if (std::optional<Settings> settings = store_ ? store_->TakeSettings() : std::nullopt) {
        settings_ = std::move(*settings);
        LogEvent("settings: " + OneLine(FormatSettings(settings_)));
        UseSettings();
    }
    const std::optional<SavedState> saved = store_ ? store_->TakeLoaded() : std::nullopt;
    if (!saved) return;
    if (!listMode_) {
        view_->SetStretch(Stretched());
        UpdateTitle();
        UpdateMark();
    }
    const bool added = library_.Count() > 0; // 読み終える前に、利用者が追加した
    std::vector<uint64_t> restored;
    uint64_t selected = 0;
    for (const SavedFolder& folder : saved->folders) {
        const size_t count = library_.Count(), index = library_.Add(folder.path, folder.lastViewed);
        if (library_.Count() != count) restored.push_back(library_.At(index).id);
        if (&folder == &saved->folders[saved->current]) selected = library_.At(index).id;
    }
    ArrangeFolders();
    stateLoaded_ = true;
    if (listMode_) RefreshTiles(library_.IndexOf(selected).value_or(0));
    for (const uint64_t id : restored) ShowCopy(*library_.IndexOf(id)); // 複製の記録を、先に読み終えていた分
    for (size_t i = 0; i < library_.Count(); ++i) // 見えている順に確かめる
        if (std::ranges::binary_search(restored, library_.At(i).id)) reloads_.Add(Describe(i), false, false);
    StartChecks();
    if (added) SaveState();
}

void MainWindow::SaveState()
{
    KillTimer(hwnd_, kSaveTimer);
    saveTimer_ = false;
    if (!store_ || !stateLoaded_) return;
    SavedState state;
    const std::optional<size_t> current = CurrentIndex();
    state.folders.reserve(library_.Count());
    for (const size_t i : library_.ManualOrder()) { // 並べ替えていても、手動の順で保存する
        const FolderEntry& entry = library_.At(i);
        const bool viewing = i == current && !listMode_ && state_.Pages();
        state.folders.push_back({entry.path, viewing ? state_.PageId() : entry.lastViewed});
    }
    const size_t selected = listMode_ ? tiles_->Selected() : current.value_or(0);
    if (selected < library_.Count()) state.current = library_.At(selected).manual;
    store_->Save(state);
    RecordView();
    if (recordsChanged_) store_->SaveRecords(records_.All());
    recordsChanged_ = false;
}

void MainWindow::SaveSoon()
{
    if (saveTimer_ || !store_) return;
    saveTimer_ = SetTimer(hwnd_, kSaveTimer, static_cast<UINT>(saveDelay_.count()), nullptr) != 0;
}
void MainWindow::OnPreloaded()
{
    bool nearby = false, show = false, failed = false, representative = false;
    const size_t page = state_.Position().Index();
    uint64_t id = 0;
    std::optional<size_t> index; // 続けて同じフォルダーのものが届くことが多い
    for (const Preloader::Event& event : preloader_->TakeEvents()) {
        if (event.kind == Preloader::Event::Kind::OutOfMemory) {
            failed = true;
            continue;
        }
        if (event.key.folder != id) index = library_.IndexOf(id = event.key.folder);
        if (!index) continue;
        if (event.kind == Preloader::Event::Kind::Failed) LogPage(*index, event.key.page);
        if (event.kind == Preloader::Event::Kind::Measured) {
            library_.SetSource(*index, event.key.page, event.size);
            ReplanSoon();
            continue;
        }
        if (listMode_ && event.key.page == library_.Representative(*index)) {
            representative = true;
            if (event.kind == Preloader::Event::Kind::Failed) tiles_->Redraw(*index);
        }
        if (listMode_ || id != current_) continue;
        const size_t distance = event.key.page > page ? event.key.page - page : page - event.key.page;
        nearby |= distance <= kNearDistance && event.kind == Preloader::Event::Kind::Decoded;
        show |= distance == 0;
    }
    if (representative) UpdateThumbnails();
    if (show) ShowPage();
    if (failed) {
        // これ以上下げられなくても計画を渡し直す。続けて失敗したページは Preloader があきらめる。
        budget_.ReduceAfterFailure();
        Replan();
    } else if (nearby) {
        PrepareNearPages();
    }
}

ImageView::ImagePtr MainWindow::FindImage(size_t page) const { return preloader_->Find({current_, page}); }

void MainWindow::WatchMemory()
{
    const MemoryStatus memory = GetMemoryStatus();
    UpdateNotice(); // 保存の失敗と回復は、通知されない
    const auto now = std::chrono::steady_clock::now();
    if (now >= nextExpiry_ && (!store_ || stateLoaded_) && (Settled() || now > started_ + kLongestExpiryDelay)) { // 起動の処理を遅らせない
        nextExpiry_ = now + kExpiryInterval;
        ExpireHistory();
    }
    if (memory.installed && budget_.Update(memory.available, memory.installed, std::chrono::steady_clock::now())) Replan();
}

void MainWindow::OnTimer(UINT_PTR timer)
{
    if (timer == kLoadingTimer) {
        if (!listMode_) ShowState();
    } else if (timer == kSettleTimer) {
        KillTimer(hwnd_, kSettleTimer);
        settled_ = true;
        if (planReduced_) Replan(); // 表示中のページを、本来の画質に戻す
    } else if (timer == kStartTimer) {
        FinishStartCheck(true);
    } else if (timer == kReplanTimer) {
        Replan();
    } else if (timer == kSaveTimer) {
        SaveState();
    } else if (timer == kMemoryTimer) {
        WatchMemory();
    } else if (timer == kProgressTimer) {
        OnProgress();
    } else if (timer == kSlowTimer) {
        // 大きな PDF を読んでいる間は、進んでいる限り、応答があるものとする
        if (const auto progress = LoadingProgress(); progress && progress->done != slowDone_) {
            slowDone_ = progress->done;
            return;
        }
        KillTimer(hwnd_, kSlowTimer);
        slow_ = true;
        if (!listMode_ && state_.CurrentScreen() == Screen::Loading) ShowState();
    } else if (timer == kNoticeTimer) {
        KillTimer(hwnd_, kNoticeTimer);
        noticeTimer_ = false;
        reloadShown_ = true;
        UpdateNotice();
    } else if (timer == kOpeningTimer) {
        opening_ = Opening();
        UpdateNotice();
    } else if (timer == kCompletionTimer) {
        ClearCompletion();
        UpdateNotice();
    } else if (timer == kCheckingTimer) {
        KillTimer(hwnd_, kCheckingTimer);
        checkingTimer_ = false;
        checkingShown_ = true;
        UpdateNotice();
    } else if (timer == kRetryTimer) {
        for (const ReloadFolder& folder : retries_.TakeDue(std::chrono::steady_clock::now()))
            if (const std::optional<size_t> index = library_.IndexOf(folder.id)) Check(*index, false, false);
        if (!retries_.Pending()) {
            KillTimer(hwnd_, kRetryTimer);
            retryTimer_ = false;
        }
    } else if (timer == kPageRetryTimer) {
        KillTimer(hwnd_, kPageRetryTimer);
        if (listMode_ || !state_.Pages() || state_.CurrentScreen() != Screen::Error) return;
        pageRequest_ = state_.BeginPage(); // 読めるまで、理由を表示しておく
        preloader_->Retry({current_, state_.Position().Index()});
    } else if (timer == kViewTimer) {
        KillTimer(hwnd_, kViewTimer);
        viewTimer_ = false;
        viewed_ = !listMode_;
        RecordView();
        SaveSoon();
    } else if (timer == kOrderLockedTimer) {
        KillTimer(hwnd_, kOrderLockedTimer);
        orderLocked_ = false;
        UpdateNotice();
    } else if (timer == kRatingTimer) {
        HideRating();
    } else if (timer == kExportTimer) {
        KillTimer(hwnd_, kExportTimer);
        if (export_ == ExportState::Done) export_ = ExportState::None;
        exportShown_ = export_ == ExportState::Running;
        UpdateNotice();
    } else if (timer == kDeletionTimer) {
        if (!DeletionBusy()) {
            SetDeletionState(DeletionState::None);
            return;
        }
        deletionShown_ = true;
        UpdateNotice();
        OnDeletion(); // ほかの画面を閉じるのを待っていた分
    } else if (timer == kRecoverTimer) {
        KillTimer(hwnd_, kRecoverTimer);
        Recover();
    } else if (timer == kFullscreenTimer && beforeFullscreen_) {
        ShowEdges();
    }
}

// 全画面で、マウスを寄せた端に、下部バーか登録解除ボタンを出す。
void MainWindow::ShowEdges()
{
    RECT window{};
    GetWindowRect(hwnd_, &window);
    const std::optional<POINT> cursor = cursor_(hwnd_);
    const Size area{static_cast<uint32_t>(window.right - window.left), static_cast<uint32_t>(window.bottom - window.top)};
    const ScreenEdge edge = cursor ? EdgeAt(cursor->x - window.left, cursor->y - window.top, area, bar_->Height(), edge_->Width()) : ScreenEdge::None;
    const auto now = std::chrono::steady_clock::now();
    const bool bar = autoHide_.Update(edge == ScreenEdge::Bottom || bar_->HasFocus(), now);
    const bool button = edgeHide_.Update(edge == ScreenEdge::Right || edge_->Pressed(), now) && !listMode_ && CurrentIndex();
    if (bar == barVisible_ && button == edgeVisible_) return;
    barVisible_ = bar;
    edgeVisible_ = button;
    Layout();
}

void MainWindow::AfterMove(bool moved)
{
    if (!moved) return;
    settled_ = false;
    SetTimer(hwnd_, kSettleTimer, kSettleDelayMs, nullptr);
    UpdateBar();
    StartPage();
    SaveSoon();
}

void MainWindow::StartPage()
{
    detailRequest_ = 0;
    pageFailures_ = 0;
    KillTimer(hwnd_, kPageRetryTimer);
    pageRequest_ = state_.BeginPage();
    preloader_->Retry({current_, state_.Position().Index()}); // 前に失敗したページも、開くたびに読み直す
    ShowPage();
    // 描画は、溜まった入力を処理した後の WM_PAINT で行う。画面の更新を待つ前に、次の先読みを始める。
    Replan();
}

// 用意できていれば表示する。できていなければ、前の画像を少しの間だけ残す。
void MainWindow::ShowPage()
{
    const size_t page = state_.Position().Index();
    if (ImageView::ImagePtr image = preloader_->Find({current_, page})) {
        const bool newPage = state_.FinishPage(pageRequest_, LoadError::None);
        if (newPage) view_->ResetZoom();
        view_->SetStretch(Stretched());
        KillTimer(hwnd_, kLoadingTimer);
        loadingTimer_ = false;
        view_->ShowImage(std::move(image), PageLabel());
        UpdateMark();
        if (!viewed_ && !viewTimer_ && !forgotten_) viewTimer_ = SetTimer(hwnd_, kViewTimer, static_cast<UINT>(viewDelay_.count()), nullptr) != 0;
        ResetWaiting();
        UpdateNotice();
    } else if (const LoadError error = preloader_->Error({current_, page}); error != LoadError::None) {
        if (!state_.FinishPage(pageRequest_, error)) return;
        if (const auto delay = RetryDelay(error, pageFailures_++)) SetTimer(hwnd_, kPageRetryTimer, static_cast<UINT>(delay->count()), nullptr);
        ShowState();
    } else {
        ShowPageSoon();
    }
}

void MainWindow::ShowPageSoon()
{
    if (!waiting_) waiting_ = SetTimer(hwnd_, kSlowTimer, static_cast<UINT>(slowDelay_.count()), nullptr) != 0;
    if (loadingTimer_) return; // めくり続けても、最初に待ち始めた時刻から数える
    loadingTimer_ = true;
    SetTimer(hwnd_, kLoadingTimer, kLoadingDelayMs, nullptr);
}

void MainWindow::ReplanSoon()
{
    if (!replanTimer_) replanTimer_ = SetTimer(hwnd_, kReplanTimer, kReplanDelayMs, nullptr) != 0;
}

void MainWindow::Replan()
{
    if (replanTimer_) KillTimer(hwnd_, kReplanTimer);
    replanTimer_ = false;
    if (!preloader_ || !loader_) return;
    const Size area = view_->Area();
    if (area.width == 0 || area.height == 0) return;
    plannedArea_ = area;
    library_.SetArea(area);
    const uint64_t limit = budget_.Limit(), worst = DecodedBytes(area);
    // GPU へ転送する分とタイルの画像は「その他」の枠を使う。足りない分は、先読みの枠から引いておく。
    const uint64_t uploads = listMode_ ? 0 : std::min(limit / 2, worst * (1 + 2 * kNearDistance));
    plannedDetail_ = DetailCost();
    const uint64_t others = uploads + plannedDetail_ + thumbnails_->Bytes();
    const uint64_t shortage = others > limit / 8 ? std::min(others - limit / 8, limit / 4 * 3) : 0;
    const PlanBudget budget = SplitBudget(limit - shortage);
    const std::optional<size_t> index = CurrentIndex();
    const Plan plan = listMode_ || !index
        ? BuildListPlan(library_.Plans(), listMode_ ? tiles_->Visible() : ListPosition{library_.Shown(), 0, library_.Shown()}, worst, budget, library_.Shown())
        : BuildPlan(library_.Plans(), {*index, state_.Position().Index(), state_.Direction(), settled_}, worst, budget, planReduced_ && !settled_, library_.Shown());
    planReduced_ = plan.hasCurrent && plan.reduced;
    std::vector<uint64_t> ids(library_.Count());
    for (size_t i = 0; i < ids.size(); ++i) ids[i] = library_.At(i).id;
    preloader_->SetPlan(plan, ids, area, limit);
    PrepareNearPages();
}

void MainWindow::PrepareNearPages()
{
    const uint64_t others = thumbnails_->Bytes() + plannedDetail_;
    if (listMode_ || !state_.Pages()) {
        view_->Prepare({});
        preloader_->SetExternalBytes(others);
        return;
    }
    const size_t current = state_.Position().Index(), count = state_.Position().Count();
    const uint64_t room = budget_.Limit() / 4; // 上限が小さいときは、表示中の分だけにする
    uint64_t bytes = 0;
    std::vector<ImageView::ImagePtr> images;
    const auto add = [&](size_t page) {
        ImageView::ImagePtr image = preloader_->Find({current_, page});
        if (!image || bytes + image->ByteCount() > room) return;
        bytes += image->ByteCount();
        images.push_back(std::move(image));
    };
    add(current);
    for (size_t distance = 1; distance <= kNearDistance; ++distance)
        for (const bool forward : {state_.Direction() > 0, state_.Direction() < 0}) {
            if (forward && distance < count - current) add(current + distance);
            if (!forward && distance <= current) add(current - distance);
        }
    view_->Prepare(std::move(images));
    preloader_->SetExternalBytes(bytes + others);
}
void MainWindow::OnAreaChanged()
{
    if (IsIconic(hwnd_) || view_->Area() == plannedArea_) return;
    UpdateThumbnails();
    Replan();
    RequestDetail();
}

void MainWindow::RequestDetail()
{
    const std::optional<Size> wanted = listMode_ ? std::nullopt : view_->WantedDetail();
    if (!wanted) {
        detailRequest_ = 0;
    } else if (!detailRequest_ || detailSize_ != *wanted) {
        const uint64_t request = ++lastDetailRequest_;
        const size_t page = state_.Position().Index();
        const PageInfo& info = (*state_.Pages())[page];
        loader_->RequestPages({{request, JoinPath(ToWide(state_.Folder()), ToWide(state_.PageName())), *wanted,
                                preloader_->FindFile({current_, page}), info.pdfPage, info.direct, preloader_->FindPdf({current_, page})}});
        detailSize_ = *wanted; // 要求が失敗したら、次の機会にやり直す
        detailRequest_ = request;
    }
    UpdateDetailCost();
}

// 表示中と要求中の、拡大用の画像の分。手元と GPU の両方に置くので2倍になる。
uint64_t MainWindow::DetailCost() const { return 2 * (view_->DetailBytes() + (detailRequest_ ? DecodedBytes(detailSize_) : 0)); }

// 拡大用の画像が増減したら、その分だけ先読みを減らすか、元に戻す。
void MainWindow::UpdateDetailCost()
{
    if (DetailCost() != plannedDetail_) Replan();
}

void MainWindow::ShowState()
{
    KillTimer(hwnd_, kLoadingTimer);
    loadingTimer_ = false;
    view_->ResetZoom();
    const bool loading = state_.CurrentScreen() == Screen::Loading;
    if (!loading) ResetWaiting();
    loadingShown_ = loading;
    switch (state_.CurrentScreen()) {
    case Screen::Welcome: view_->ShowText(LoadText(IDS_WELCOME)); break;
    case Screen::Loading: ShowLoading(); break;
    case Screen::Error: {
        const std::wstring name = PageLabel();
        std::wstring text = LoadText(ErrorText(state_.Error(), !name.empty()));
        if (!name.empty()) text += L"\n" + name;
        view_->ShowText(text);
        break;
    }
    case Screen::Page: break; // 画像は ShowPage で渡す
    }
    UpdateMark();
    UpdateNotice();
}

// 「読み込み中」の表示。全体を読み終えるまで待つ PDF では、読めた割合を添える
void MainWindow::ShowLoading()
{
    const std::optional<Preloader::Progress> progress = LoadingProgress();
    if (progress && !progressTimer_) progressTimer_ = SetTimer(hwnd_, kProgressTimer, kProgressMs, nullptr) != 0;
    if (slow_) view_->ShowText(LoadText(IDS_NO_RESPONSE));
    else if (progress && progress->total) view_->ShowText(FormatText(IDS_LOADING_PERCENT, {std::to_wstring(std::min<uint64_t>(100, progress->done * 100 / progress->total))}));
    else view_->ShowText(LoadText(IDS_LOADING));
}

std::optional<Preloader::Progress> MainWindow::LoadingProgress() const
{
    if (listMode_ || !state_.Pages() || state_.CurrentScreen() != Screen::Loading) return std::nullopt;
    return preloader_->ReadProgress({current_, state_.Position().Index()});
}

void MainWindow::OnProgress()
{
    const std::optional<Preloader::Progress> progress = LoadingProgress();
    if (!progress || !loadingShown_) {
        KillTimer(hwnd_, kProgressTimer);
        progressTimer_ = false;
        return;
    }
    if (progress->done == progressDone_) return;
    progressDone_ = progress->done;
    if (std::exchange(slow_, false)) { // 応答が戻った。また止まったら、知らせ直す
        SetTimer(hwnd_, kSlowTimer, static_cast<UINT>(slowDelay_.count()), nullptr);
        UpdateNotice();
    }
    ShowLoading();
}

// 利用者に示すページの名前。PDF なら、その中での位置を添える
std::wstring MainWindow::PageLabel() const
{
    if (!state_.Pages()) return {};
    const PageInfo& page = (*state_.Pages())[state_.Position().Index()];
    if (page.pdfPages < 2) return ToWide(page.name);
    return FormatText(IDS_PDF_PAGE, {ToWide(page.name), std::to_wstring(page.pdfPage), std::to_wstring(page.pdfPages)});
}

void MainWindow::UpdateBar()
{
    if (listMode_) bar_->SetPage(0, 0);
    else bar_->SetPage(state_.Position().Index(), state_.Position().Count());
    if (listMode_) bar_->SetZoom(100, false, false);
    bar_->SetList(!listMode_);
    bar_->SetListButtons(listMode_);
    UpdatePosition();
    UpdateNotice();
}

// 全画面では下部バーが隠れるので、現在位置を画像に重ねる。
void MainWindow::UpdatePosition()
{
    if (beforeFullscreen_ && !listMode_) view_->SetPosition(state_.Position().Index(), state_.Position().Count());
    else view_->SetPosition(0, 0);
}

void MainWindow::SetFullscreen(bool fullscreen)
{
    if (fullscreen == beforeFullscreen_.has_value()) return;
    if (fullscreen) {
        WINDOWPLACEMENT placement{sizeof placement};
        if (!GetWindowPlacement(hwnd_, &placement)) {
            LogFailure("GetWindowPlacement", GetLastError());
            return;
        }
        beforeFullscreen_ = placement;
        autoHide_.Reset();
        edgeHide_.Reset();
        barVisible_ = false;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_POPUP | WS_CLIPCHILDREN | WS_VISIBLE);
        CoverMonitor();
        markFullscreen_(hwnd_, true);
        SetTimer(hwnd_, kFullscreenTimer, kFullscreenIntervalMs, nullptr);
    } else {
        KillTimer(hwnd_, kFullscreenTimer);
        markFullscreen_(hwnd_, false);
        const WINDOWPLACEMENT placement = *beforeFullscreen_;
        beforeFullscreen_.reset();
        barVisible_ = true;
        edgeVisible_ = false;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, kStyle | WS_VISIBLE);
        SetWindowPlacement(hwnd_, &placement);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    bar_->SetFullscreen(fullscreen);
    UpdatePosition();
    UpdateNotice();
    Layout();
    OnAreaChanged();
}

void MainWindow::CoverMonitor()
{
    MONITORINFO monitor{sizeof monitor};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const RECT& r = monitor.rcMonitor;
    SetWindowPos(hwnd_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
}

void MainWindow::OnDpiChanged(const RECT& suggested)
{
    bar_->Rebuild();
    notice_->Rebuild();
    if (beforeFullscreen_) {
        CoverMonitor();
    } else {
        SetWindowPos(hwnd_, nullptr, suggested.left, suggested.top, suggested.right - suggested.left, suggested.bottom - suggested.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    Layout();
    tiles_->Rebuild();
    InvalidateRect(view_->Handle(), nullptr, FALSE);
}

void MainWindow::Layout()
{
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int barHeight = bar_->Height();
    const int viewHeight = beforeFullscreen_ ? client.bottom : std::max(0L, client.bottom - barHeight);
    // 帯は画像に重ねる。画像の大きさを変えると、先読みした画像を作り直すことになる。一覧では、最下段が隠れないように縮める。
    const SIZE notice = notice_->Measure();
    const bool strip = notice_->Visible() && !notice_->Centered();
    SetWindowPos(view_->Handle(), nullptr, 0, 0, client.right, viewHeight, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(tiles_->Handle(), nullptr, 0, 0, client.right, std::max(0L, viewHeight - (strip ? notice.cy : 0)), SWP_NOZORDER | SWP_NOACTIVATE);
    RECT place{0, client.bottom - (barVisible_ ? barHeight : 0) - notice.cy, client.right, 0};
    if (notice_->Centered()) {
        const int width = std::min(static_cast<int>(notice.cx), static_cast<int>(client.right));
        const int below = viewHeight / 2 + ScaleForDpi(kCenteredNoticeOffset, GetDpiForWindow(hwnd_));
        place = {(client.right - width) / 2, std::max(0, std::min(below, viewHeight - static_cast<int>(notice.cy))), (client.right - width) / 2 + width, 0};
    }
    edge_->Place(client.right, client.bottom - (barVisible_ ? barHeight : 0), edgeVisible_); // 帯とバーは、この上に重ねる
    SetWindowPos(notice_->Handle(), HWND_TOP, place.left, place.top, place.right - place.left, notice.cy,
                 SWP_NOACTIVATE | (notice_->Visible() ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    // 全画面では画像の上に重ねる。画像の大きさは変えない。
    SetWindowPos(bar_->Handle(), HWND_TOP, 0, client.bottom - barHeight, client.right, barHeight,
                 SWP_NOACTIVATE | (barVisible_ ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    if (!barVisible_ && bar_->HasFocus()) SetFocus(Content());
}

} // namespace iv
