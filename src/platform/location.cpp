#include "platform/location.h"

#include "platform/handles.h"
#include "platform/win_error.h"

#include <winioctl.h>

#include <algorithm>

namespace iv {

namespace {

constexpr int kNetworkReads = 4, kRemovableReads = 2, kSolidStateReads = 8, kHardDiskReads = 2;

template <class T>
bool QueryStorage(HANDLE volume, STORAGE_PROPERTY_ID id, T& result)
{
    STORAGE_PROPERTY_QUERY query{id, PropertyStandardQuery};
    DWORD bytes = 0;
    return DeviceIoControl(volume, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, &result, sizeof result, &bytes, nullptr) != FALSE;
}

} // namespace

LocationKind GetLocationKind(const std::wstring& path)
{
    if (path.starts_with(L"\\\\") && !path.starts_with(L"\\\\?\\")) return LocationKind::Network;
    if (path.size() < 2 || path[1] != L':') return LocationKind::Network; // 判定できなければネットワークと同じに扱う
    switch (GetDriveTypeW(std::wstring{path[0], L':', L'\\'}.c_str())) {
    case DRIVE_REMOTE: return LocationKind::Network;
    case DRIVE_FIXED:
    case DRIVE_RAMDISK: return LocationKind::Fixed;
    default: return LocationKind::Removable; // 取り外したドライブは DRIVE_NO_ROOT_DIR になる
    }
}

int ReadConcurrency(const std::wstring& path)
{
    switch (GetLocationKind(path)) {
    case LocationKind::Network: return kNetworkReads;
    case LocationKind::Removable: return kRemovableReads;
    case LocationKind::Fixed: break;
    }
    // アクセス権を求めずに開くので、管理者権限は要らない。
    const UniqueHandle volume(CreateFileW((L"\\\\.\\" + path.substr(0, 2)).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                          OPEN_EXISTING, 0, nullptr));
    if (!volume) return kNetworkReads;
    STORAGE_DEVICE_DESCRIPTOR device{};
    if (QueryStorage(volume.Get(), StorageDeviceProperty, device) && device.BusType == BusTypeUsb) return kRemovableReads;
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
    if (!QueryStorage(volume.Get(), StorageDeviceSeekPenaltyProperty, seek)) return kNetworkReads;
    return seek.IncursSeekPenalty ? kHardDiskReads : kSolidStateReads;
}

std::wstring ConnectionName(const std::wstring& path)
{
    std::wstring name = path;
    if (name.starts_with(L"\\\\?\\UNC\\")) name = L"\\\\" + name.substr(8);
    else if (name.starts_with(L"\\\\?\\")) name = name.substr(4);
    name.resize(std::min(name.size(), name.find(L'\\', name.starts_with(L"\\\\") ? 2 : 0)));
    CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
    return name;
}

MemoryStatus GetMemoryStatus()
{
    MEMORYSTATUSEX status{sizeof status};
    if (!GlobalMemoryStatusEx(&status)) {
        LogFailure("GlobalMemoryStatusEx", GetLastError());
        return {};
    }
    return {status.ullTotalPhys, status.ullAvailPhys};
}

} // namespace iv
