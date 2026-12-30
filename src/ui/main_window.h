#pragma once

#include "core/auto_hide.h"
#include "core/memory_budget.h"
#include "core/preload_plan.h"
#include "core/viewer_state.h"
#include "platform/page_loader.h"
#include "platform/preloader.h"
#include "ui/bottom_bar.h"
#include "ui/image_view.h"
#include "ui/window.h"

#include <memory>
#include <optional>
#include <string>

namespace iv {

class MainWindow : public Window<MainWindow> {
public:
    struct Options {
        uint64_t memoryLimit = 0; // 0 なら搭載メモリから決める
        std::chrono::milliseconds restoreDelay = std::chrono::seconds(60);
        int decodeThreads = 0; // 0 なら自動
    };

    MainWindow() : MainWindow(Options{}) {}
    explicit MainWindow(const Options& options); // 計測とテストで条件を変える
    ~MainWindow();

    // 子ウィンドウにフォーカスがあっても働くキーを処理する。処理したら true
    bool PreTranslate(const MSG& message);
    void OpenFolder(const std::wstring& path);

    ImageView& View() { return *view_; }
    const ViewerState& State() const { return state_; }
    const Preloader& Preload() const { return *preloader_; }
    // 表示中のフォルダーの、展開済みの画像。なければ null
    ImageView::ImagePtr FindImage(size_t page) const;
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
    void OnDpiChanged(const RECT& suggested);
    void ChooseFolder();

    void OnPreloaded();
    void WatchMemory();

    void AfterMove(bool moved);
    void StartPage();
    void ShowPage();
    void ShowPageSoon();
    void Replan();
    void PrepareNearPages();
    void UpdateCosts();
    void OnAreaChanged();
    void RequestDetail();
    uint64_t DetailCost() const;
    void UpdateDetailCost();
    void ShowState();
    void UpdateBar();

    void SetFullscreen(bool fullscreen);
    void CoverMonitor();
    void Layout();

    ViewerState state_;
    std::unique_ptr<ImageView> view_;
    std::unique_ptr<BottomBar> bar_;
    std::unique_ptr<PageLoader> loader_;
    std::unique_ptr<Preloader> preloader_;
    MemoryBudget budget_;
    std::vector<PlanFolder> folders_; // 今は1件だけ。一覧ができたら増やす
    std::vector<Size> sources_;       // ページごとの元の大きさ。0 なら未確認
    Size plannedArea_;
    uint64_t plannedDetail_ = 0; // 計画に織り込んだ、拡大用の画像の分
    uint64_t pageRequest_ = 0;   // 表示を待っているページの番号
    uint64_t detailRequest_ = 0; // 拡大用の画像の番号
    uint64_t lastDetailRequest_ = 0;
    Size detailSize_;            // 要求中の拡大用の大きさ
    bool settled_ = true;
    bool planReduced_ = false;
    bool loadingTimer_ = false;
    int wheel_ = 0; // 1段階に満たないホイールの回転
    AutoHide autoHide_;
    bool barVisible_ = true;
    bool sizing_ = false; // ウィンドウの端をドラッグしている間
    std::optional<WINDOWPLACEMENT> beforeFullscreen_; // 値があれば全画面
};

} // namespace iv
