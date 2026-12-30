#include "ui/main_window.h"

#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "ui/resource.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

namespace iv {

namespace {

constexpr UINT kLoadedMessage = WM_APP + 1; // 結果は PageLoader が持つので、引数は使わない
constexpr UINT_PTR kLoadingTimer = 1;       // フォルダーを開いて 100ms 経ったら「読み込み中」を出す
constexpr UINT kLoadingDelayMs = 100;
constexpr UINT_PTR kFullscreenTimer = 2; // 全画面で、バーを出すか確かめる
constexpr UINT kFullscreenIntervalMs = 100;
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

MainWindow::MainWindow()
{
    const UINT dpi = GetDpiForSystem();
    Create(L"ImageViewerMain", LoadText(IDS_APP_NAME).c_str(), kStyle, WS_EX_CONTROLPARENT, nullptr,
           ScaleForDpi(kInitialSize.cx, dpi), ScaleForDpi(kInitialSize.cy, dpi));
    view_ = std::make_unique<ImageView>(hwnd_);
    bar_ = std::make_unique<BottomBar>(hwnd_);
    loader_ = std::make_unique<PageLoader>([hwnd = hwnd_] {
        if (!PostMessageW(hwnd, kLoadedMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 結果は PageLoader に残る
    });
    DragAcceptFiles(hwnd_, TRUE);
    Layout();
    ShowState();
    UpdateBar();
    SetFocus(view_->Handle());
}

MainWindow::~MainWindow() = default;

std::optional<LRESULT> MainWindow::OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case kLoadedMessage: OnLoaded(); return 0;
    case WM_COMMAND: OnCommand(LOWORD(wParam)); return 0;
    case WM_TIMER: OnTimer(wParam); return 0;
    case WM_DROPFILES: OnDrop(wParam); return 0;
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED || !bar_) return 0;
        Layout();
        if (!sizing_) RequestPageIfAreaChanged();
        return 0;
    case WM_ENTERSIZEMOVE: sizing_ = true; return 0;
    case WM_EXITSIZEMOVE:
        sizing_ = false;
        RequestPageIfAreaChanged();
        return 0;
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
        loader_.reset(); // 応答しない保存場所があっても、1秒以内に終わる
        PostQuitMessage(0);
        return 0;
    default: return std::nullopt;
    }
}

bool MainWindow::PreTranslate(const MSG& message)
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
    loader_->OpenFolder(state_.BeginOpen(ToUtf8(path)), path);
    SetTimer(hwnd_, kLoadingTimer, kLoadingDelayMs, nullptr);
    const std::wstring trimmed = path.ends_with(L'\\') ? path.substr(0, path.size() - 1) : path;
    SetWindowTextW(hwnd_, (trimmed.substr(trimmed.rfind(L'\\') + 1) + L" - " + LoadText(IDS_APP_NAME)).c_str());
    UpdateBar();
}

void MainWindow::OnLoaded()
{
    for (LoadedFolder& folder : loader_->TakeFolders()) {
        if (!state_.FinishOpen(folder.id, folder.error, std::move(folder.pages))) continue;
        UpdateBar();
        if (state_.CurrentScreen() == Screen::Error) ShowState();
        else RequestPage(); // 「読み込み中」は kLoadingTimer が出す
    }
    for (LoadedPage& page : loader_->TakePages()) {
        if (!state_.FinishPage(page.id, page.error)) continue;
        if (page.error == LoadError::None) {
            KillTimer(hwnd_, kLoadingTimer);
            view_->ShowImage(std::move(page.image), ToWide(state_.PageName()));
        } else {
            ShowState();
        }
        RequestPageIfAreaChanged(); // 読んでいる間に大きさが変わった場合
    }
}

void MainWindow::OnTimer(UINT_PTR timer)
{
    if (timer == kLoadingTimer) {
        ShowState();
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
    ShowState();
    UpdateBar();
    RequestPage();
}

void MainWindow::RequestPage()
{
    const std::string name = state_.PageName();
    if (name.empty()) return;
    requestedArea_ = view_->Area();
    loader_->RequestPages({{state_.BeginPage(), JoinPath(ToWide(state_.Folder()), ToWide(name)), requestedArea_}});
}

void MainWindow::RequestPageIfAreaChanged()
{
    if (IsIconic(hwnd_) || view_->Area() == requestedArea_) return;
    if (state_.CurrentScreen() == Screen::Loading || (state_.CurrentScreen() == Screen::Page && view_->NeedsNewSize())) RequestPage();
}

void MainWindow::ShowState()
{
    KillTimer(hwnd_, kLoadingTimer);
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
    case Screen::Page: break; // 画像は OnLoaded で渡す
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
    RequestPageIfAreaChanged();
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
