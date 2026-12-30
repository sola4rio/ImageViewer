#include "platform/copy_folder.h"

#include "core/settings.h"
#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/handles.h"
#include "platform/location.h"
#include "platform/win_error.h"

#include <shlobj_core.h>

#include <algorithm>

namespace iv {

namespace {

// リンクなどをたどった、本当の場所。調べられなければ空
std::wstring ResolvedPath(const std::wstring& path)
{
    const UniqueHandle folder(CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!folder) return {};
    std::wstring resolved(32768, L'\0');
    const DWORD length = GetFinalPathNameByHandleW(folder.Get(), resolved.data(), static_cast<DWORD>(resolved.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (length == 0 || length >= resolved.size()) {
        LogFailure("GetFinalPathNameByHandleW", GetLastError());
        return {};
    }
    resolved.resize(length);
    return resolved;
}

bool Overlaps(const std::wstring& path, const std::vector<std::string>& opened)
{
    const std::string key = PathKey(ToUtf8(path));
    return std::ranges::any_of(opened, [&key](const std::string& folder) { return FoldersOverlap(key, folder); });
}

FolderProblem CheckExisting(const std::wstring& path, const std::vector<std::string>& opened)
{
    const std::wstring resolved = ResolvedPath(path);
    if (resolved.starts_with(L"\\\\?\\UNC\\")) return FolderProblem::Network;
    if (!resolved.empty() && Overlaps(resolved, opened)) return FolderProblem::Overlap;
    const UniqueHandle probe(CreateFileW(JoinPath(path, L"write-test.tmp").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                         FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (probe) return FolderProblem::None;
    LogFailure("CreateFileW", GetLastError());
    return FolderProblem::NotWritable;
}

} // namespace

FolderProblem CheckCopyFolder(const std::wstring& path, const std::vector<std::string>& opened)
{
    if (path.starts_with(L"\\\\")) return FolderProblem::Network;
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\') return FolderProblem::Invalid;
    if (GetLocationKind(path) == LocationKind::Network) return FolderProblem::Network;
    if (Overlaps(path, opened)) return FolderProblem::Overlap;
    const std::wstring full = ExtendedPath(path);
    const bool existed = GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (const int code = SHCreateDirectoryExW(nullptr, path.c_str(), nullptr); code != ERROR_SUCCESS && code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) {
        LogFailure("SHCreateDirectoryExW", static_cast<DWORD>(code));
        return FolderProblem::NotWritable;
    }
    const FolderProblem problem = CheckExisting(full, opened);
    if (problem != FolderProblem::None && !existed && !RemoveDirectoryW(full.c_str())) LogFailure("RemoveDirectoryW", GetLastError());
    return problem;
}

} // namespace iv
