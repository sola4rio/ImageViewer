#include "ui/main_window.h"
#include "ui/resource.h"

#include <objbase.h>

namespace {

struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~ComScope()
    {
        if (SUCCEEDED(result)) CoUninitialize();
    }
};

int Run(int show)
{
    const ComScope com;
    if (FAILED(com.result)) iv::LogFailure("CoInitializeEx", static_cast<DWORD>(com.result));
    const INITCOMMONCONTROLSEX controls{sizeof controls, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&controls)) iv::LogFailure("InitCommonControlsEx", GetLastError());

    iv::MainWindow window;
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
