#include "ui/taskbar.h"

#include "platform/win_error.h"

#include <shobjidl.h>
#include <wrl/client.h>

namespace iv {

void MarkFullscreen(HWND window, bool fullscreen)
{
    Microsoft::WRL::ComPtr<ITaskbarList2> taskbar;
    if (const HRESULT hr = CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&taskbar)); FAILED(hr))
        return LogFailure("CoCreateInstance(CLSID_TaskbarList)", static_cast<DWORD>(hr));
    if (const HRESULT hr = taskbar->HrInit(); FAILED(hr)) return LogFailure("ITaskbarList2::HrInit", static_cast<DWORD>(hr));
    if (const HRESULT hr = taskbar->MarkFullscreenWindow(window, fullscreen); FAILED(hr)) LogFailure("ITaskbarList2::MarkFullscreenWindow", static_cast<DWORD>(hr));
}

} // namespace iv
