#include "platform/monitors.h"

#include "platform/win_error.h"

#include <windows.h>

namespace iv {

std::vector<Size> MonitorSizes()
{
    std::vector<HMONITOR> monitors;
    const auto collect = [](HMONITOR monitor, HDC, RECT*, LPARAM list) noexcept -> BOOL {
        try {
            reinterpret_cast<std::vector<HMONITOR>*>(list)->push_back(monitor);
            return TRUE;
        } catch (const std::bad_alloc&) {
            return FALSE;
        }
    };
    if (!EnumDisplayMonitors(nullptr, nullptr, collect, reinterpret_cast<LPARAM>(&monitors))) LogFailure("EnumDisplayMonitors", GetLastError());
    std::vector<Size> sizes;
    for (const HMONITOR monitor : monitors) {
        MONITORINFO info{sizeof info};
        if (!GetMonitorInfoW(monitor, &info)) continue; // 調べる間に外された
        const RECT& area = info.rcMonitor;
        sizes.push_back({static_cast<uint32_t>(area.right - area.left), static_cast<uint32_t>(area.bottom - area.top)});
    }
    return sizes;
}

} // namespace iv