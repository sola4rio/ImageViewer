#include "platform/win_error.h"

#include <cstdio>

namespace iv {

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

LoadError ClassifyError(DWORD code, LocationKind location)
{
    switch (code) {
    case ERROR_SUCCESS: return LoadError::None;

    case ERROR_LOGON_FAILURE:
    case ERROR_SESSION_CREDENTIAL_CONFLICT:
    case ERROR_ACCOUNT_LOCKED_OUT:
    case ERROR_ACCOUNT_DISABLED:
    case ERROR_ACCOUNT_RESTRICTION:
    case ERROR_PASSWORD_EXPIRED:
    case ERROR_PASSWORD_MUST_CHANGE:
    case ERROR_INVALID_PASSWORD:
    case ERROR_NO_SUCH_USER:
    case ERROR_LOGON_TYPE_NOT_GRANTED: return LoadError::Authentication;

    case ERROR_BAD_NETPATH:
    case ERROR_NETNAME_DELETED:
    case ERROR_NETWORK_UNREACHABLE:
    case ERROR_HOST_UNREACHABLE:
    case ERROR_CONNECTION_ABORTED:
    case ERROR_CONNECTION_REFUSED:
    case ERROR_NO_NET_OR_BAD_PATH:
    case ERROR_UNEXP_NET_ERR:
    case ERROR_REM_NOT_LIST:
    case ERROR_SMB1_NOT_AVAILABLE:
    case ERROR_SEM_TIMEOUT: return LoadError::Unreachable;

    case ERROR_NOT_READY:
    case ERROR_DEVICE_NOT_CONNECTED:
    case ERROR_NO_SUCH_DEVICE: return LoadError::DriveMissing;

    case ERROR_ACCESS_DENIED:
    case ERROR_NETWORK_ACCESS_DENIED: return LoadError::AccessDenied;

    case ERROR_PATH_NOT_FOUND:
        return location == LocationKind::Removable ? LoadError::DriveMissing : LoadError::NotFound;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_NET_NAME: return LoadError::NotFound;

    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: return LoadError::InUse;

    case ERROR_DIRECTORY: return LoadError::NotFolder;

    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
    case ERROR_COMMITMENT_LIMIT: return LoadError::OutOfMemory;

    case ERROR_CLOUD_FILE_SYNC_ROOT_METADATA_CORRUPT:
    case ERROR_CLOUD_FILE_PROVIDER_NOT_RUNNING:
    case ERROR_CLOUD_FILE_METADATA_CORRUPT:
    case ERROR_CLOUD_FILE_NOT_IN_SYNC:
    case ERROR_CLOUD_FILE_NOT_SUPPORTED:
    case ERROR_CLOUD_FILE_INVALID_REQUEST:
    case ERROR_CLOUD_FILE_VALIDATION_FAILED:
    case ERROR_CLOUD_FILE_AUTHENTICATION_FAILED:
    case ERROR_CLOUD_FILE_INSUFFICIENT_RESOURCES:
    case ERROR_CLOUD_FILE_NETWORK_UNAVAILABLE:
    case ERROR_CLOUD_FILE_UNSUCCESSFUL:
    case ERROR_CLOUD_FILE_IN_USE:
    case ERROR_CLOUD_FILE_REQUEST_ABORTED:
    case ERROR_CLOUD_FILE_REQUEST_CANCELED:
    case ERROR_CLOUD_FILE_REQUEST_TIMEOUT:
    case ERROR_CLOUD_FILE_ACCESS_DENIED:
    case ERROR_CLOUD_FILE_PROVIDER_TERMINATED: return LoadError::Download;

    default: return LoadError::ReadFailed;
    }
}

void LogFailure(const char* api, DWORD code) noexcept
{
    char text[200];
    _snprintf_s(text, _TRUNCATE, "ImageViewer: %s failed: %lu (0x%08lX)\n", api, code, code);
    OutputDebugStringA(text);
}

} // namespace iv
