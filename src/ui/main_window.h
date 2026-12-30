#pragma once

#include "core/auto_hide.h"
#include "core/viewer_state.h"
#include "platform/page_loader.h"
#include "ui/bottom_bar.h"
#include "ui/image_view.h"
#include "ui/window.h"

#include <memory>
#include <optional>
#include <string>

namespace iv {

class MainWindow : public Window<MainWindow> {
public:
    MainWindow();
    ~MainWindow();

    // 子ウィンドウにフォーカスがあっても働くキーを処理する。処理したら true
    bool PreTranslate(const MSG& message);
    void OpenFolder(const std::wstring& path);

    ImageView& View() { return *view_; }
    const ViewerState& State() const { return state_; }

private:
    friend class Window<MainWindow>;

    std::optional<LRESULT> OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void OnCommand(int command);
    void OnTimer(UINT_PTR timer);
    void OnDrop(WPARAM drop);
    void OnLoaded();
    void OnDpiChanged(const RECT& suggested);
    void ChooseFolder();

    void AfterMove(bool moved);
    void RequestPage();
    void RequestPageIfAreaChanged();
    void ShowState();
    void UpdateBar();

    void SetFullscreen(bool fullscreen);
    void CoverMonitor();
    void Layout();

    ViewerState state_;
    std::unique_ptr<ImageView> view_;
    std::unique_ptr<BottomBar> bar_;
    std::unique_ptr<PageLoader> loader_;
    Size requestedArea_;
    AutoHide autoHide_;
    bool barVisible_ = true;
    bool sizing_ = false; // ウィンドウの端をドラッグしている間
    std::optional<WINDOWPLACEMENT> beforeFullscreen_; // 値があれば全画面
};

} // namespace iv
