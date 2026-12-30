#include "ui/main_window.h"

#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "ui/resource.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>

namespace iv {

namespace {

constexpr UINT kLoadedMessage = WM_APP + 1; // 結果は PageLoader が持つので、引数は使わない
constexpr UINT kPreloadedMessage = WM_APP + 2; // 同じく Preloader が持つ
constexpr UINT_PTR kLoadingTimer = 1; // 間に合わなければ「読み込み中」を出す
constexpr UINT kLoadingDelayMs = 80;
constexpr UINT_PTR kFullscreenTimer = 2; // 全画面で、バーを出すか確かめる
constexpr UINT kFullscreenIntervalMs = 100;
constexpr UINT_PTR kSettleTimer = 3; // めくりが止まったことを知る
constexpr UINT kSettleDelayMs = 200;
constexpr UINT_PTR kMeasuredTimer = 4; // 画像の大きさの反映を、100ms 分まとめる
constexpr UINT kMeasuredDelayMs = 100;
constexpr UINT_PTR kMemoryTimer = 5; // PC の空きメモリを確かめる
constexpr UINT kMemoryIntervalMs = 1000;
constexpr UINT_PTR kRecoverTimer = 6; // メモリの確保に失敗して途中で止まった処理を、やり直す
constexpr UINT kRecoverDelayMs = 100;
constexpr uint64_t kOnlyFolder = 1; // 一覧ができるまで、フォルダーは1つだけ
constexpr size_t kNearDistance = 2; // GPU へ転送しておく前後の枚数
constexpr DWORD kStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
constexpr SIZE kInitialSize{1024, 768}; // 96 DPI 基準
constexpr SIZE kMinimumSize{480, 320};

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
    case LoadError::TooLarge: return IDS_ERROR_TOO_LARGE;
    case LoadError::OutOfMemory: return IDS_ERROR_OUT_OF_MEMORY;
    default: return IDS_ERROR_READ_FAILED;
    }
}

} // namespace

MainWindow::MainWindow(const Options& options)
    : budget_(options.memoryLimit ? options.memoryLimit : DefaultMemoryLimit(GetMemoryStatus().installed), options.restoreDelay)
{
    const UINT dpi = GetDpiForSystem();
    Create(L"ImageViewerMain", LoadText(IDS_APP_NAME).c_str(), kStyle, WS_EX_CONTROLPARENT, nullptr,
           ScaleForDpi(kInitialSize.cx, dpi), ScaleForDpi(kInitialSize.cy, dpi));
    view_ = std::make_unique<ImageView>(hwnd_);
    bar_ = std::make_unique<BottomBar>(hwnd_);
    loader_ = std::make_unique<PageLoader>([hwnd = hwnd_] {
        if (!PostMessageW(hwnd, kLoadedMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 結果は PageLoader に残る
    });
    preloader_ = std::make_unique<Preloader>([hwnd = hwnd_] {
        if (!PostMessageW(hwnd, kPreloadedMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 結果は Preloader に残る
    }, Preloader::Functions{}, options.decodeThreads);
    view_->SetZoomObserver([this] {
        const Zoom& zoom = view_->ZoomState();
        const bool image = state_.CurrentScreen() == Screen::Page;
        bar_->SetZoom(zoom.Percent(), image && zoom.CanZoomIn(), image && zoom.CanZoomOut());
        RequestDetail();
    });
    SetTimer(hwnd_, kMemoryTimer, kMemoryIntervalMs, nullptr);
    DragAcceptFiles(hwnd_, TRUE);
    Layout();
    ShowState();
    UpdateBar();
    SetFocus(view_->Handle());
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
    if (folders_.empty()) {
        if (state_.CurrentScreen() == Screen::Error) ShowState();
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
    case WM_COMMAND: OnCommand(LOWORD(wParam)); return 0;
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
        if ((GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) == 0 || !view_) return std::nullopt;
        wheel_ += GET_WHEEL_DELTA_WPARAM(wParam);
        const int steps = wheel_ / WHEEL_DELTA;
        wheel_ %= WHEEL_DELTA;
        POINT at{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(view_->Handle(), &at);
        if (steps != 0) view_->ZoomBy(steps, Point{double(at.x), double(at.y)});
        return 0;
    }
    case WM_SETFOCUS:
        if (view_) SetFocus(view_->Handle());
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
        if (view_) InvalidateRect(view_->Handle(), nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND: return 1; // 子ウィンドウが全体を覆う
    case WM_DESTROY:
        // 応答しない保存場所があっても、それぞれ1秒以内に終わる。
        if (preloader_) preloader_->Clear();
        loader_.reset();
        PostQuitMessage(0);
        return 0;
    default: return std::nullopt;
    }
}

bool MainWindow::HandleKey(const MSG& message)
{
    if (message.message != WM_KEYDOWN || (message.hwnd != hwnd_ && !IsChild(hwnd_, message.hwnd))) return false;
    if (GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0) return false;
    const bool repeated = (message.lParam & (1 << 30)) != 0;
    switch (message.wParam) {
    case VK_F11:
        if (!repeated) SetFullscreen(!beforeFullscreen_);
        return true;
    case VK_ESCAPE:
        SetFocus(view_->Handle());
        if (beforeFullscreen_ && !repeated) SetFullscreen(false);
        return true;
    case VK_TAB:
        if (bar_->HasFocus()) {
            SetFocus(view_->Handle());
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
    if (bar_->HasFocus()) return false; // 矢印と Enter は、標準のツールバーが処理する
    switch (message.wParam) {
    case VK_LEFT: AfterMove(state_.MoveBy(-1)); return true;
    case VK_RIGHT: AfterMove(state_.MoveBy(1)); return true;
    case VK_HOME: AfterMove(state_.MoveToFirst()); return true;
    case VK_END: AfterMove(state_.MoveToLast()); return true;
    default: return false;
    }
}

void MainWindow::OnCommand(int command)
{
    switch (command) {
    case IDC_OPEN: ChooseFolder(); break;
    case IDC_PREVIOUS: AfterMove(state_.MoveBy(-1)); break;
    case IDC_NEXT: AfterMove(state_.MoveBy(1)); break;
    case IDC_FULLSCREEN: SetFullscreen(!beforeFullscreen_); break;
    case IDC_ZOOM_IN: view_->ZoomBy(1); break;
    case IDC_ZOOM_OUT: view_->ZoomBy(-1); break;
    default: break;
    }
}

void MainWindow::ChooseFolder()
{
    using Microsoft::WRL::ComPtr;
    const auto check = [this](HRESULT hr, const char* api) {
        if (SUCCEEDED(hr)) return true;
        if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            LogFailure(api, static_cast<DWORD>(hr));
            MessageBoxW(hwnd_, LoadText(IDS_OPEN_FAILED).c_str(), LoadText(IDS_APP_NAME).c_str(), MB_OK | MB_ICONWARNING);
        }
        return false;
    };
    ComPtr<IFileOpenDialog> dialog;
    if (!check(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)), "FileOpenDialog")) return;
    if (!check(dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST), "IFileDialog::SetOptions")) return;
    if (!check(dialog->Show(hwnd_), "IFileDialog::Show")) return;
    ComPtr<IShellItem> item;
    if (!check(dialog->GetResult(&item), "IFileDialog::GetResult")) return;
    PWSTR path = nullptr;
    if (!check(item->GetDisplayName(SIGDN_FILESYSPATH, &path), "IShellItem::GetDisplayName")) return;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owner(path, CoTaskMemFree);
    OpenFolder(path);
}

void MainWindow::OnDrop(WPARAM wParam)
{
    struct Finish {
        HDROP drop;
        ~Finish() { DragFinish(drop); }
    } const files{reinterpret_cast<HDROP>(wParam)};
    // 複数のフォルダーは、一覧ができてから扱う。今は最初の1つだけを開く。
    std::wstring path(DragQueryFileW(files.drop, 0, nullptr, 0), L'\0');
    if (path.empty() || DragQueryFileW(files.drop, 0, path.data(), static_cast<UINT>(path.size() + 1)) == 0) return;
    OpenFolder(path);
}

void MainWindow::OpenFolder(const std::wstring& path)
{
    pageRequest_ = detailRequest_ = 0;
    preloader_->Clear();
    folders_.clear();
    sources_.clear();
    planReduced_ = false;
    const uint64_t request = state_.BeginOpen(ToUtf8(path));
    try {
        loader_->OpenFolder(request, path);
        ShowPageSoon();
    } catch (const std::exception& e) { // メモリかスレッドが足りない
        LogFailure(e.what(), 0);
        state_.FinishOpen(request, LoadError::OutOfMemory, nullptr);
        ShowState();
    }
    const std::wstring trimmed = path.ends_with(L'\\') ? path.substr(0, path.size() - 1) : path;
    SetWindowTextW(hwnd_, (trimmed.substr(trimmed.rfind(L'\\') + 1) + L" - " + LoadText(IDS_APP_NAME)).c_str());
    UpdateBar();
}

void MainWindow::OnLoaded()
{
    for (LoadedFolder& folder : loader_->TakeFolders()) {
        if (!state_.FinishOpen(folder.id, folder.error, folder.pages)) continue;
        UpdateBar();
        if (state_.CurrentScreen() == Screen::Error) {
            ShowState();
            continue;
        }
        try {
            PlanFolder plan;
            plan.pages.reserve(folder.pages->size());
            for (const PageInfo& page : *folder.pages) plan.pages.push_back({page.bytes, 0, page.notDownloaded});
            sources_.assign(folder.pages->size(), Size{});
            preloader_->SetFolder(kOnlyFolder, ToWide(state_.Folder()), folder.pages, folder.readConcurrency);
            folders_.assign(1, std::move(plan));
        } catch (const std::exception& e) { // メモリかスレッドが足りない。開き直せるように、理由を示す
            LogFailure(e.what(), 0);
            preloader_->Clear();
            folders_.clear();
            state_.FinishPage(state_.BeginPage(), LoadError::OutOfMemory);
            ShowState();
            continue;
        }
        settled_ = true;
        StartPage();
    }
    for (LoadedPage& page : loader_->TakePages()) {
        if (page.id != detailRequest_) continue;
        detailRequest_ = 0;
        // 失敗しても、今の画像を引き伸ばしたまま見られる。
        if (page.error == LoadError::None) view_->ShowDetail(std::make_shared<const Image>(std::move(page.image)));
        UpdateDetailCost();
    }
}

void MainWindow::OnPreloaded()
{
    bool nearby = false, show = false, failed = false;
    const size_t current = state_.Position().Index();
    for (const Preloader::Event& event : preloader_->TakeEvents()) {
        const size_t page = event.key.page;
        if (page >= sources_.size()) continue;
        const size_t distance = page > current ? page - current : current - page;
        switch (event.kind) {
        case Preloader::Event::Kind::Measured:
            sources_[page] = event.size;
            SetTimer(hwnd_, kMeasuredTimer, kMeasuredDelayMs, nullptr);
            break;
        case Preloader::Event::Kind::Decoded: nearby |= distance <= kNearDistance; [[fallthrough]];
        case Preloader::Event::Kind::Failed: show |= distance == 0; break;
        case Preloader::Event::Kind::OutOfMemory: failed = true; break;
        }
    }
    if (show) ShowPage();
    if (failed) {
        // これ以上下げられなくても計画を渡し直す。続けて失敗したページは Preloader があきらめる。
        budget_.ReduceAfterFailure();
        Replan();
    } else if (nearby) {
        PrepareNearPages();
    }
}

ImageView::ImagePtr MainWindow::FindImage(size_t page) const { return preloader_->Find({kOnlyFolder, page}); }

void MainWindow::WatchMemory()
{
    const MemoryStatus memory = GetMemoryStatus();
    if (memory.installed && budget_.Update(memory.available, memory.installed, std::chrono::steady_clock::now())) Replan();
}

void MainWindow::OnTimer(UINT_PTR timer)
{
    if (timer == kLoadingTimer) {
        ShowState();
    } else if (timer == kSettleTimer) {
        KillTimer(hwnd_, kSettleTimer);
        settled_ = true;
        if (planReduced_) Replan(); // 表示中のページを、本来の画質に戻す
    } else if (timer == kMeasuredTimer) {
        KillTimer(hwnd_, kMeasuredTimer);
        UpdateCosts();
        Replan();
    } else if (timer == kMemoryTimer) {
        WatchMemory();
    } else if (timer == kRecoverTimer) {
        KillTimer(hwnd_, kRecoverTimer);
        Recover();
    } else if (timer == kFullscreenTimer && beforeFullscreen_) {
        POINT cursor{};
        RECT window{};
        GetCursorPos(&cursor);
        GetWindowRect(hwnd_, &window);
        const bool nearBottom = cursor.x >= window.left && cursor.x < window.right && cursor.y < window.bottom &&
                                cursor.y >= window.bottom - bar_->Height() &&
                                GetAncestor(WindowFromPoint(cursor), GA_ROOT) == hwnd_;
        const bool visible = autoHide_.Update(nearBottom || bar_->HasFocus(), std::chrono::steady_clock::now());
        if (visible != barVisible_) {
            barVisible_ = visible;
            Layout();
        }
    }
}

void MainWindow::AfterMove(bool moved)
{
    if (!moved) return;
    settled_ = false;
    SetTimer(hwnd_, kSettleTimer, kSettleDelayMs, nullptr);
    UpdateBar();
    StartPage();
}

void MainWindow::StartPage()
{
    detailRequest_ = 0;
    pageRequest_ = state_.BeginPage();
    preloader_->Retry({kOnlyFolder, state_.Position().Index()}); // 前に失敗したページも、開くたびに読み直す
    ShowPage();
    // 描画は、溜まった入力を処理した後の WM_PAINT で行う。画面の更新を待つ前に、次の先読みを始める。
    Replan();
}

// 用意できていれば表示する。できていなければ、前の画像を少しの間だけ残す。
void MainWindow::ShowPage()
{
    const size_t page = state_.Position().Index();
    if (ImageView::ImagePtr image = preloader_->Find({kOnlyFolder, page})) {
        const bool newPage = state_.FinishPage(pageRequest_, LoadError::None);
        if (newPage) view_->ResetZoom();
        KillTimer(hwnd_, kLoadingTimer);
        loadingTimer_ = false;
        view_->ShowImage(std::move(image), ToWide(state_.PageName()));
    } else if (const LoadError error = preloader_->Error({kOnlyFolder, page}); error != LoadError::None) {
        if (state_.FinishPage(pageRequest_, error)) ShowState();
    } else {
        ShowPageSoon();
    }
}

void MainWindow::ShowPageSoon()
{
    if (loadingTimer_) return; // めくり続けても、最初に待ち始めた時刻から数える
    loadingTimer_ = true;
    SetTimer(hwnd_, kLoadingTimer, kLoadingDelayMs, nullptr);
}

void MainWindow::Replan()
{
    if (folders_.empty() || !preloader_) return;
    const Size area = view_->Area();
    if (area.width == 0 || area.height == 0) return;
    plannedArea_ = area;
    const uint64_t limit = budget_.Limit(), worst = DecodedBytes(area);
    // GPU へ転送する分は「その他」の枠を使う。足りない分は、先読みの枠から引いておく。
    const uint64_t uploads = std::min(limit / 2, worst * (1 + 2 * kNearDistance));
    plannedDetail_ = DetailCost();
    const uint64_t others = uploads + plannedDetail_;
    const uint64_t shortage = others > limit / 8 ? std::min(others - limit / 8, limit / 4 * 3) : 0;
    const PlanPosition position{0, state_.Position().Index(), state_.Direction(), settled_};
    const Plan plan = BuildPlan(folders_, position, worst, SplitBudget(limit - shortage), planReduced_ && !settled_);
    planReduced_ = plan.reduced;
    preloader_->SetPlan(plan, {kOnlyFolder}, area, limit);
    PrepareNearPages();
}

void MainWindow::PrepareNearPages()
{
    const size_t current = state_.Position().Index(), count = state_.Position().Count();
    const uint64_t room = budget_.Limit() / 4; // 上限が小さいときは、表示中の分だけにする
    uint64_t bytes = 0;
    std::vector<ImageView::ImagePtr> images;
    const auto add = [&](size_t page) {
        ImageView::ImagePtr image = preloader_->Find({kOnlyFolder, page});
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
    preloader_->SetExternalBytes(bytes + plannedDetail_);
}

void MainWindow::UpdateCosts()
{
    if (folders_.empty()) return;
    const Size area = view_->Area();
    std::vector<PlanPage>& pages = folders_.front().pages;
    for (size_t i = 0; i < pages.size(); ++i)
        if (sources_[i].width) pages[i].decodedBytes = DecodedBytes(Fit(sources_[i], area));
}

void MainWindow::OnAreaChanged()
{
    if (IsIconic(hwnd_) || view_->Area() == plannedArea_) return;
    UpdateCosts();
    Replan();
    RequestDetail();
}

void MainWindow::RequestDetail()
{
    const std::optional<Size> wanted = view_->WantedDetail();
    if (!wanted) {
        detailRequest_ = 0;
    } else if (!detailRequest_ || detailSize_ != *wanted) {
        const uint64_t request = ++lastDetailRequest_;
        const size_t page = state_.Position().Index();
        loader_->RequestPages({{request, JoinPath(ToWide(state_.Folder()), ToWide(state_.PageName())), *wanted,
                                preloader_->FindFile({kOnlyFolder, page})}});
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
    switch (state_.CurrentScreen()) {
    case Screen::Welcome: view_->ShowText(LoadText(IDS_WELCOME)); break;
    case Screen::Loading: view_->ShowText(LoadText(IDS_LOADING)); break;
    case Screen::Error: {
        const std::string name = state_.PageName();
        std::wstring text = LoadText(ErrorText(state_.Error(), !name.empty()));
        if (!name.empty()) text += L"\n" + ToWide(name);
        view_->ShowText(text);
        break;
    }
    case Screen::Page: break; // 画像は ShowPage で渡す
    }
}

void MainWindow::UpdateBar() { bar_->SetPage(state_.Position().Index(), state_.Position().Count()); }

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
        barVisible_ = false;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_POPUP | WS_CLIPCHILDREN | WS_VISIBLE);
        CoverMonitor();
        SetTimer(hwnd_, kFullscreenTimer, kFullscreenIntervalMs, nullptr);
    } else {
        KillTimer(hwnd_, kFullscreenTimer);
        const WINDOWPLACEMENT placement = *beforeFullscreen_;
        beforeFullscreen_.reset();
        barVisible_ = true;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, kStyle | WS_VISIBLE);
        SetWindowPlacement(hwnd_, &placement);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    bar_->SetFullscreen(fullscreen);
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
    if (beforeFullscreen_) {
        CoverMonitor();
    } else {
        SetWindowPos(hwnd_, nullptr, suggested.left, suggested.top, suggested.right - suggested.left, suggested.bottom - suggested.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    Layout();
    InvalidateRect(view_->Handle(), nullptr, FALSE);
}

void MainWindow::Layout()
{
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int barHeight = bar_->Height();
    const int viewHeight = beforeFullscreen_ ? client.bottom : std::max(0L, client.bottom - barHeight);
    SetWindowPos(view_->Handle(), nullptr, 0, 0, client.right, viewHeight, SWP_NOZORDER | SWP_NOACTIVATE);
    // 全画面では画像の上に重ねる。画像の大きさは変えない。
    SetWindowPos(bar_->Handle(), HWND_TOP, 0, client.bottom - barHeight, client.right, barHeight,
                 SWP_NOACTIVATE | (barVisible_ ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    if (!barVisible_ && bar_->HasFocus()) SetFocus(view_->Handle());
}

} // namespace iv
