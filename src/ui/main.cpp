#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/state_store.h"
#include "ui/main_window.h"
#include "ui/resource.h"

#include <objbase.h>
#include <shellapi.h>

#include <functional>

namespace {

constexpr wchar_t kInstanceProperty[] = L"ImageViewer.Instance";

struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ComScope()
    {
        if (SUCCEEDED(result)) CoUninitialize();
    }
};

// 設定などを保存する場所。テストでは「--data-folder パス」で差し替え、利用者のデータに触れない。
std::wstring StateFolder()
{
    int count = 0;
    const std::unique_ptr<PWSTR, decltype(&LocalFree)> arguments(CommandLineToArgvW(GetCommandLineW(), &count), LocalFree);
    for (int i = 1; arguments && i + 1 < count; ++i)
        if (arguments.get()[i] == std::wstring_view(L"--data-folder")) return arguments.get()[i + 1];
    return iv::DefaultStateFolder();
}

bool ActivateExisting(HANDLE instance)
{
    HWND window = nullptr;
    while ((window = FindWindowExW(nullptr, window, L"ImageViewerMain", nullptr)) != nullptr) {
        if (GetPropW(window, kInstanceProperty) != instance) continue;
        if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
        SetForegroundWindow(GetLastActivePopup(window)); // 設定画面などを出していれば、そちらを前に出す
        return true;
    }
    return false;
}

// 同じ場所に保存するアプリを、1つだけにする。
class SingleInstance {
public:
    explicit SingleInstance(const std::wstring& folder)
        : id_(reinterpret_cast<HANDLE>(std::hash<std::string>{}(iv::PathKey(iv::ToUtf8(folder))) | 1)),
          mutex_(CreateMutexW(nullptr, FALSE, (L"Local\\ImageViewer-" + std::to_wstring(reinterpret_cast<uintptr_t>(id_))).c_str()))
    {
        if (!mutex_) iv::LogFailure("CreateMutexW", GetLastError());
        // 既にあるウィンドウを前に出す。終了の途中か起動の途中なら、少し待つ。
        for (int i = 0; mutex_ && i < 100; ++i) {
            const DWORD wait = WaitForSingleObject(mutex_.Get(), 50);
            owned_ = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
            if (owned_ || ActivateExisting(id_)) return;
        }
    }
    ~SingleInstance()
    {
        if (owned_) ReleaseMutex(mutex_.Get());
    }
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool ShouldRun() const { return owned_ || !mutex_; }
    void Mark(HWND window) const { SetPropW(window, kInstanceProperty, id_); }

private:
    HANDLE id_; // ハンドルではなく、見分けるための値
    iv::UniqueHandle mutex_;
    bool owned_ = false;
};

int Run(int show)
{
    const ComScope com;
    if (FAILED(com.result)) iv::LogFailure("CoInitializeEx", static_cast<DWORD>(com.result));
    const INITCOMMONCONTROLSEX controls{sizeof controls, ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&controls)) iv::LogFailure("InitCommonControlsEx", GetLastError());

    iv::MainWindow::Options options;
    options.stateFolder = StateFolder();
    if (!options.stateFolder.empty()) options.copies.folder = iv::JoinPath(options.stateFolder, L"copies");
    const SingleInstance instance(options.stateFolder); // window より後に破棄し、保存が終わってから次を起動させる
    if (!instance.ShouldRun()) return 0;
    iv::MainWindow window(options);
    instance.Mark(window.Handle());
    ShowWindow(window.Handle(), show);
    MSG message;
    while (true) {
        const BOOL result = GetMessageW(&message, nullptr, 0, 0);
        if (result == 0) return static_cast<int>(message.wParam);
        if (result < 0) {
            iv::LogFailure("GetMessageW", GetLastError());
            return 1;
        }
        if (window.PreTranslate(message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int show)
{
    try {
        return Run(show);
    } catch (const std::exception& e) {
        iv::LogFailure(e.what(), 0);
        MessageBoxW(nullptr, iv::LoadText(IDS_START_FAILED).c_str(), iv::LoadText(IDS_APP_NAME).c_str(), MB_OK | MB_ICONERROR);
        return 1;
    }
}
