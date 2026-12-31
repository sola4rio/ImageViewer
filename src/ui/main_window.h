#pragma once

#include "core/app_update.h"
#include "core/auto_hide.h"
#include "core/folder_records.h"
#include "core/library.h"
#include "core/memory_budget.h"
#include "core/notice.h"
#include "core/open_tally.h"
#include "core/settings.h"
#include "core/reload_queue.h"
#include "core/viewer_state.h"
#include "platform/copy_store.h"
#include "platform/date_time.h"
#include "platform/file_deleter.h"
#include "platform/handles.h"
#include "platform/monitors.h"
#include "platform/natural_order.h"
#include "platform/page_loader.h"
#include "platform/preloader.h"
#include "platform/sign_in.h"
#include "platform/state_store.h"
#include "platform/text_file.h"
#include "platform/thumbnail.h"
#include "ui/bottom_bar.h"
#include "ui/edge_button.h"
#include "ui/filter_dialog.h"
#include "ui/folder_picker.h"
#include "ui/folder_tiles.h"
#include "ui/history_dialog.h"
#include "ui/image_view.h"
#include "ui/notice_bar.h"
#include "ui/ratings_dialog.h"
#include "ui/settings_dialog.h"
#include "ui/taskbar.h"
#include "ui/window.h"
#include "version.h"

#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace iv {

// マウスの画面上の位置。window の手前に、ほかのウィンドウがあれば空
std::optional<POINT> CursorOver(HWND window);

class MainWindow : public Window<MainWindow> {
public:
    struct Options {
        uint64_t memoryLimit = 0; // 0 なら搭載メモリから決める
        std::chrono::milliseconds restoreDelay = std::chrono::seconds(60);
        int decodeThreads = 0; // 0 なら自動
        std::wstring stateFolder; // 一覧を保存する場所。空なら保存しない
        std::chrono::milliseconds saveDelay = std::chrono::seconds(5); // 最後に見た位置を保存するまで
        std::chrono::milliseconds slowDelay = std::chrono::seconds(10); // 「応答がありません」と知らせるまで
        PageLoader::ReadFolderFunction readFolder; // 空なら、保存場所から読む
        Preloader::Functions pageFunctions;
        std::function<SignInResult(HWND, const std::wstring&)> signIn = SignIn;
        CopyStore::Options copies; // folder が空なら複製しない
        std::function<std::vector<Size>()> monitorSizes = MonitorSizes;
        std::function<void(HWND, bool)> markFullscreen = MarkFullscreen;
        std::function<std::optional<POINT>(HWND)> cursor = CursorOver;
        std::function<std::vector<std::wstring>(HWND, const std::wstring&)> pickFolders = PickFolders;
        std::function<bool(const std::wstring&)> folderExists = FolderExists; // ワーカーから呼ぶ
        std::function<bool(HWND)> confirmExit; // 保存できないまま終了するか。空なら確認画面を出す
        std::function<std::optional<Settings>(HWND, const SettingsContext&)> editSettings = EditSettings;
        std::chrono::milliseconds viewDelay = std::chrono::seconds(1); // 画像を表示してから、「見た」と数えるまで
        std::function<uint64_t()> now = UtcSeconds;
        std::function<std::optional<std::string>(HWND, const HistoryContext&)> showHistory = ShowHistory;
        std::function<bool(HWND, size_t)> confirmClear; // 履歴をすべて消すか。空なら確認画面を出す
        std::function<bool(HWND, const CopyStore::Storage&, size_t)> confirmClearCopies; // 複製をすべて消すか。空なら確認画面を出す
        std::function<bool(HWND, size_t)> confirmRemove; // 複数のフォルダーを一覧から外すか。空なら確認画面を出す
        std::function<bool(HWND, size_t count, size_t hidden)> confirmReset; // すべてのフォルダーを最初のページに戻すか。空なら確認画面を出す
        std::function<std::optional<RatingSet>(HWND, const RatingsContext&)> chooseRatings = ChooseRatings;
        std::function<std::optional<FolderFilter>(HWND, const FilterContext&)> chooseFilter = iv::ChooseFilter;
        std::function<std::optional<std::wstring>(HWND)> pickCsvFile = PickCsvFile;
        std::function<DWORD(const std::wstring&, std::string_view, const std::stop_token&)> exportFile = ExportTextFile;
        std::function<bool(HWND, size_t count)> confirmClearMarks; // count 件の削除の印を外すか。空なら確認画面を出す
        std::function<bool(HWND, const DeletionSummary&)> confirmDelete; // 印を付けた画像を消すか。空なら確認画面を出す
        std::function<DeletionPlan(const std::wstring&, const std::vector<FileMark>&, const std::stop_token&)> planDeletion = PlanDeletion;
        std::function<DeletionResult(const std::wstring&, const std::vector<FileMark>&, DeleteMethod, const std::function<void()>&, const std::stop_token&)> deleteFiles = DeleteFiles;
        std::chrono::milliseconds completedTime = std::chrono::seconds(3); // 開き終えたことを知らせておく時間。0 なら知らせない
        std::chrono::milliseconds troubleTime = std::chrono::seconds(10);  // その中に、読めないものがあったとき
        std::string version = IV_VERSION_TEXT; // 起動しているアプリの版
        std::function<std::optional<AppVersion>()> findVersion; // 配布元にある版。ワーカーから呼ぶ。空なら、インストールした版でないので確かめない
        std::function<bool()> openUpdate; // 更新の画面を開く。ワーカーから呼ぶ
    };

    MainWindow() : MainWindow(Options{}) {}
    explicit MainWindow(const Options& options); // 計測とテストで条件を変える
    ~MainWindow();

    // 子ウィンドウにフォーカスがあっても働くキーを処理する。処理したら true
    bool PreTranslate(const MSG& message);
    void OpenFolder(const std::wstring& path) { OpenFolders({path}); }
    // すべて追加し、最初の1件を表示する。
    void OpenFolders(std::vector<std::wstring> paths);
    // 一覧から外す。元のフォルダーには触れない。
    void RemoveFolder(size_t index) { RemoveFolders({index}); }
    void ShowList();
    // 一覧モードでは選択中の、それ以外では表示中のフォルダーを再読み込みする。
    void Reload();
    void ReloadAll();
    void OpenSettings();
    void OpenHistory();
    // 一覧の並び順を変える。一覧モードでだけ働く
    void SetOrder(FolderOrder order);
    // 表示中か、一覧で選んだすべてのフォルダーに評価を付ける。0 なら消す
    void Rate(int rating);
    void HideRating();
    // 表示中の画像に削除の印を付けるか、外す
    void ToggleMark();
    // 表示中か、一覧で選んだすべてのフォルダーの、印を付けた画像を消す。確認画面を出す
    void DeleteMarked();
    void ClearMarks();
    // 一覧を絞り込む。空なら解除する
    void SetFilter(const FolderFilter& filter);

    NoticeBar& Notices() { return *notice_; }
    EdgeButton& Unregister() { return *edge_; }
    ImageView& View() { return *view_; }
    FolderTiles& Tiles() { return *tiles_; }
    const Settings& CurrentSettings() const { return settings_; }
    const Library& Folders() const { return library_; }
    const FolderRecords& Records() const { return records_; }
    bool ListShown() const { return listMode_; }
    ImageView::ImagePtr FindThumbnail(size_t index) const { return thumbnails_->Find(library_.At(index).id); }
    const ViewerState& State() const { return state_; }
    const Preloader& Preload() const { return *preloader_; }
    // 表示中のフォルダーの、展開済みの画像。なければ null
    ImageView::ImagePtr FindImage(size_t page) const;
    // 計画の作り直しも先読みも残っていない
    bool Settled() const { return !replanTimer_ && arrived_.empty() && batches_.empty() && reloads_.Count() == 0 && preloader_->Idle(); }
    const CopyStore* Copies() const { return copies_.get(); }
    uint64_t MemoryLimit() const { return budget_.Limit(); }

private:
    friend class Window<MainWindow>;

    std::optional<LRESULT> OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);
    bool HandleKey(const MSG& message);
    void OnOutOfMemory() noexcept;
    void Recover();
    void OnCommand(int command);
    void OnTimer(UINT_PTR timer);
    void OnDrop(WPARAM drop);
    void OnLoaded();
    void OnFolder(LoadedFolder& folder);
    void OnOpened(LoadedFolder& folder);
    void OnChecked(LoadedFolder& folder);
    void OnSubfolder(const LoadedFolder& folder);
    void FinishParent(size_t index);
    void ApplyCheck(size_t index, LoadError error, const PageList& pages, int readConcurrency);
    // next は、表示中のページがなくなったときに、代わりに表示するページ
    void ApplyChanges(size_t index, const PageList& pages, int readConcurrency, const std::string& next = {});
    void OnSignedIn();
    void OnDeviceChange(WPARAM event, LPARAM data);
    void OnStateLoaded();
    void OnCopies();
    void ShowCopy(size_t index);
    void RememberListing(const LoadedFolder& folder);
    void LogPage(size_t index, size_t page) const; // 読み込みに失敗したページを、ログに残す
    bool ConfirmExit();
    std::wstring CopyFolder() const;
    void UseSettings();
    void OnThumbnails();
    void OnDpiChanged(const RECT& suggested);
    void ChooseFolder();
    void FinishStartCheck(bool timedOut);
    void PickAndOpen(const std::wstring& start);
    void OpenTogether(std::vector<std::wstring> paths);

    void OnPreloaded();
    void WatchMemory();

    std::optional<size_t> CurrentIndex() const { return library_.IndexOf(current_); }
    void ShowFolder(size_t index, bool retry = true);
    void ApplyFolder();
    void MoveFolder(int delta);
    bool Stretched() const;
    void ToggleStretch();
    // 前か次のフォルダーの位置。なければ nullopt
    std::optional<size_t> NextFolder(int delta) const;
    void OpenNext(uint64_t batch);
    void SetFolderPages(size_t index, LoadError error, PageList pages, int readConcurrency);
    ReloadFolder Describe(size_t index) const;
    void Check(size_t index, bool urgent, bool shown);
    void StartChecks();
    void StopReading(size_t index);
    void CancelLoading();
    void CancelOpening();
    OpenTally::Progress Opening() const;
    void FinishOpening();
    void Complete(size_t loaded, size_t failed, bool reloaded);
    void ClearCompletion();
    std::wstring CompletionText() const;
    void StartSignIn();
    void RefreshPage(size_t page, bool samePage, bool updated);
    void ResetWaiting();
    void UpdateNotice();
    void RemoveFolders(const std::vector<size_t>& indices);
    void RemoveViewing();
    void ShowEdges();
    void RemoveSelected(const std::vector<size_t>& indices);
    void ReloadFolders(const std::vector<size_t>& indices, bool urgent);
    struct Batch;
    void AnnounceListed(Batch& batch);
    void ForgetListed(std::vector<uint64_t> ids);
    void ReloadListed();
    std::wstring ListedText() const;
    std::optional<size_t> MoveTiles(const std::vector<size_t>& indices, size_t before);
    void SetListMode(bool list);
    void RefreshTiles(size_t selected, bool keep = false);
    FolderTiles::Tile DescribeTile(size_t index) const;
    void UpdateThumbnails();
    void RememberPosition();
    void RecordView();
    void EndView();
    std::vector<HistoryEntry> History() const;
    void RegisterFolders(const std::vector<std::string>& paths, bool urgent);
    void ForgetFolders(const std::vector<std::string>& paths);
    void ForgetAll();
    void OnForgotten(bool viewing);
    void ExpireHistory();
    void ArrangeFolders();
    void RearrangeTiles();
    void ClearFilter();
    void RenewFilterDate();
    bool Matches(const FolderEntry& entry) const;
    size_t AddFolder(const std::string& path, const std::string& lastViewed = {});
    size_t TileOf(uint64_t id) const;
    void ChooseFilter();
    void AddRated();
    UniqueMenu MakeRateMenu(const std::vector<size_t>& indices) const;
    void UpdateTitle();
    void ExportRatings();
    void OnExported();
    void EndExport(ExportState state);
    void CheckUpdate();
    void StartUpdate();
    void OnUpdate();
    // 表示中のフォルダーか、一覧で選んだすべてのフォルダー
    std::vector<size_t> Targets() const;
    bool CanMark() const;
    bool HasMarks() const;
    bool DeletionBusy() const { return deletion_ != nullptr; }
    void UpdateMark();
    void SetDeletionState(DeletionState state, bool trouble = false);
    void OnDeletion();
    void ConfirmDeletion();
    void FinishDeletion();
    void ApplyDeletion(const std::string& path, const DeletionPlan& plan, const std::vector<std::string>& deleted);
    void CancelDeletion();
    void ResetPositions(const std::vector<size_t>& indices);
    void ResetAllPositions();
    void ShowOrderMenu();
    UniqueMenu MakeOrderMenu() const;
    void OnContextMenu(HWND from, LPARAM position);
    bool CanMoveTiles();
    std::wstring TileTip(size_t index) const;
    void SaveState();
    void SaveSoon();
    HWND Content() const;

    void AfterMove(bool moved);
    void StartPage();
    void ShowPage();
    void ShowPageSoon();
    void Replan();
    void ReplanSoon();
    void PrepareNearPages();
    void OnAreaChanged();
    void RequestDetail();
    uint64_t DetailCost() const;
    void UpdateDetailCost();
    void ShowState();
    void ShowLoading();
    std::optional<Preloader::Progress> LoadingProgress() const;
    void OnProgress();
    std::wstring PageLabel() const;
    void UpdateBar();
    void UpdatePosition();

    void SetFullscreen(bool fullscreen);
    void CoverMonitor();
    void Layout();

    // 利用者が一度に開いたフォルダー。1件ずつ順に読む
    struct Batch {
        uint64_t id = 0; // PageLoader への要求の番号
        std::wstring current; // 読んでいるもの
        std::deque<std::wstring> rest;
        LoadError error = LoadError::None;
        std::vector<uint64_t> added, listed; // 一覧に加えた番号と、すでにあった番号
        OpenTally tally;
    };

    Library library_;
    uint64_t current_ = 0; // 閲覧中のフォルダーの番号。0 ならない
    bool listMode_ = true;
    std::vector<Batch> batches_;
    std::vector<uint64_t> listed_; // すでに一覧にあると知らせているフォルダー。昇順
    uint64_t lastBatch_ = 0;
    struct Completion {
        size_t loaded = 0, failed = 0;
        bool reloaded = false; // 開いたのではなく、読み直した
    };
    Completion opened_; // 開き終えた分。ほかにも開いている間、ためておく
    std::optional<Completion> completion_; // 終わったことを知らせている
    std::chrono::milliseconds completedTime_, troubleTime_;
    bool openingTimer_ = false;
    OpenTally::Progress opening_; // 帯に出している進み具合
    uint64_t showing_ = 0; // 最初の1件が見つかったら表示する Batch の番号
    std::deque<LoadedFolder> arrived_; // 処理を待っている結果
    ReloadQueue reloads_;
    RetrySchedule retries_;
    std::vector<std::pair<uint64_t, LoadError>> givenUp_; // 接続先が使えないので、確かめずに失敗とするフォルダー

    ViewerState state_;
    std::unique_ptr<ImageView> view_;
    std::unique_ptr<FolderTiles> tiles_;
    std::unique_ptr<BottomBar> bar_;
    std::unique_ptr<EdgeButton> edge_;
    std::unique_ptr<NoticeBar> notice_;
    std::unique_ptr<PageLoader> loader_;
    std::unique_ptr<Preloader> preloader_;
    std::unique_ptr<ThumbnailCache> thumbnails_;
    std::unique_ptr<CopyStore> copies_; // 複製しないときは null
    Settings settings_;
    FolderRecords records_{PathKey};
    std::function<uint64_t()> now_;
    std::function<std::vector<Size>()> monitorSizes_;
    std::function<void(HWND, bool)> markFullscreen_;
    UINT taskbarCreated_ = 0; // タスクバーが作り直されたときに届くメッセージ
    std::function<std::optional<POINT>(HWND)> cursor_;
    std::chrono::milliseconds viewDelay_;
    bool viewTimer_ = false, viewed_ = false; // 「見た」と数えるのを待っている。もう数えた
    bool forgotten_ = false; // 閲覧中に履歴から消した。開き直すまで「見た」と数えない
    bool recordsChanged_ = false; // まだ保存していない
    std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now(), nextExpiry_{}; // 期限の過ぎた履歴を、次に消す時刻
    bool orderLocked_ = false; // 並べ替えられない理由を、知らせている
    uint64_t defaultMemory_ = 0;
    std::wstring defaultCopyFolder_; // 複製しないときは空
    std::function<std::optional<Settings>(HWND, const SettingsContext&)> editSettings_;
    std::function<std::vector<std::wstring>(HWND, const std::wstring&)> pickFolders_;
    std::function<bool(const std::wstring&)> folderExists_;
    struct StartCheck;
    std::shared_ptr<StartCheck> startCheck_; // 選択画面を開く場所を確かめている間だけ
    std::function<bool(HWND)> confirmExit_;
    std::function<std::optional<std::string>(HWND, const HistoryContext&)> showHistory_;
    std::function<bool(HWND, size_t)> confirmClear_, confirmRemove_;
    std::function<bool(HWND, size_t, size_t)> confirmReset_;
    std::function<std::optional<RatingSet>(HWND, const RatingsContext&)> chooseRatings_;
    std::function<std::optional<FolderFilter>(HWND, const FilterContext&)> chooseFilter_;
    FolderFilter filter_; // 空なら絞り込んでいない。保存しない
    uint64_t filterSince_ = 0; // filter_ の日数の、初めの日が始まる時刻
    std::function<bool(HWND, const CopyStore::Storage&, size_t)> confirmClearCopies_;
    std::unique_ptr<StateStore> store_; // 保存しないときは null
    struct SignInBox;
    std::shared_ptr<SignInBox> signInBox_;
    std::function<SignInResult(HWND, const std::wstring&)> signIn_;
    struct ExportBox;
    std::shared_ptr<ExportBox> exportBox_;
    std::function<std::optional<std::wstring>(HWND)> pickCsvFile_;
    std::function<DWORD(const std::wstring&, std::string_view, const std::stop_token&)> exportFile_;
    ExportState export_ = ExportState::None;
    size_t exportCount_ = 0;
    uint64_t exportId_ = 0;
    bool exportShown_ = false; // すぐに終わる書き出しでは、「書き出し中」を出さない
    struct UpdateBox;
    std::shared_ptr<UpdateBox> updateBox_;
    std::string versionText_;
    std::function<std::optional<AppVersion>()> findVersion_;
    std::function<bool()> openUpdate_;
    UpdateState update_;
    struct DeletionJob;
    std::shared_ptr<DeletionJob> deletion_; // 確かめているか、消している間だけある
    std::function<bool(HWND, const DeletionSummary&)> confirmDelete_;
    std::function<bool(HWND, size_t)> confirmClearMarks_;
    decltype(Options::planDeletion) planDeletion_;
    decltype(Options::deleteFiles) deleteFiles_;
    DeletionState deletionState_ = DeletionState::None;
    bool deletionShown_ = false; // すぐに終わるときは、進捗を出さない
    std::wstring deletionText_;  // 終わった後の知らせ
    uint64_t lastDeletion_ = 0;
    NoticeText shownNotice_ = NoticeText::None;
    std::string signingIn_; // サインイン中の接続先。なければ空
    GroupRunner background_{1, 1};
    std::chrono::milliseconds slowDelay_;
    std::chrono::milliseconds saveDelay_;
    bool stateLoaded_ = false; // 前回の一覧を読み終えるまで、保存しない
    MemoryBudget budget_;
    Size plannedArea_;
    uint64_t plannedDetail_ = 0; // 計画に織り込んだ、拡大用の画像の分
    uint64_t openRequest_ = 0;   // ページの一覧を待っているフォルダーの番号
    uint64_t pageRequest_ = 0;   // 表示を待っているページの番号
    uint64_t detailRequest_ = 0; // 拡大用の画像の番号
    uint64_t lastDetailRequest_ = 0;
    Size detailSize_;            // 要求中の拡大用の大きさ
    bool settled_ = true;
    bool planReduced_ = false;
    bool loadingTimer_ = false;
    bool loadingShown_ = false; // 「読み込み中」を表示している
    bool waiting_ = false, slow_ = false; // 読み込みを待っている。長い間、応答がない
    bool progressTimer_ = false;
    uint64_t progressDone_ = 0, slowDone_ = 0; // 割合の表示と、応答の確認で、最後に見た読めた量
    bool noticeTimer_ = false, reloadShown_ = false; // 再読み込みが、すぐには終わらない
    bool checkingTimer_ = false, checkingShown_ = false; // 複製を表示した後の確認が、すぐには終わらない
    bool exiting_ = false; // 終了の確認画面を出している
    bool closing_ = false; // 更新のために閉じるよう、Windows に求められた
    bool editing_ = false; // 設定か履歴か確認の画面を出している
    bool retryTimer_ = false;
    int pageFailures_ = 0; // 表示中のページを、自動で読み直した回数
    bool replanTimer_ = false;
    bool saveTimer_ = false;
    int wheel_ = 0; // 1段階に満たないホイールの回転
    AutoHide autoHide_, edgeHide_;
    bool edgeVisible_ = false;
    bool barVisible_ = true;
    bool sizing_ = false; // ウィンドウの端をドラッグしている間
    std::optional<WINDOWPLACEMENT> beforeFullscreen_; // 値があれば全画面
};

} // namespace iv
