#include "platform/folder_reader.h"

#include "core/image_format.h"
#include "core/utf8.h"
#include "platform/handles.h"
#include "platform/latest_runner.h"
#include "platform/natural_order.h"
#include "platform/win_error.h"

namespace iv {

std::wstring ExtendedPath(const std::wstring& path)
{
    if (path.starts_with(L"\\\\?\\")) return path;
    const DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    std::wstring full(needed, L'\0');
    const DWORD length = needed == 0 ? 0 : GetFullPathNameW(path.c_str(), needed, full.data(), nullptr);
    if (length == 0 || length >= needed) return path;
    full.resize(length);
    if (full.starts_with(L"\\\\")) return L"\\\\?\\UNC" + full.substr(1);
    return L"\\\\?\\" + full;
}

std::wstring JoinPath(const std::wstring& folder, const std::wstring& name)
{
    return folder.ends_with(L'\\') ? folder + name : folder + L'\\' + name;
}

std::vector<PageInfo> ReadFolder(const std::wstring& path, const std::stop_token& stop)
{
    const auto fail = [&path](const char* api, DWORD code) {
        LogFailure(api, code);
        throw LoadFailure(ClassifyError(code, GetLocationKind(path)), api);
    };

    std::vector<FileEntry> files;
    {
        const IoCancelScope cancel(stop);
        if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "ReadFolder: stopped");
        WIN32_FIND_DATAW data;
        const UniqueFind find(FindFirstFileExW(JoinPath(ExtendedPath(path), L"*").c_str(), FindExInfoBasic, &data,
                                               FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
        if (!find) {
            const DWORD code = GetLastError();
            if (code == ERROR_FILE_NOT_FOUND) return {}; // 空のドライブには「.」もない
            fail("FindFirstFileExW", code);
        }
        do {
            if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "ReadFolder: stopped");
            const bool directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            std::string name = ToUtf8(data.cFileName);
            if (!directory && IsSupportedImage(name)) {
                constexpr DWORD kRecall = FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE;
                const uint64_t bytes = uint64_t{data.nFileSizeHigh} << 32 | data.nFileSizeLow;
                files.push_back({std::move(name), directory, bytes, (data.dwFileAttributes & kRecall) != 0});
            }
        } while (FindNextFileW(find.Get(), &data));
        if (const DWORD code = GetLastError(); code != ERROR_NO_MORE_FILES) fail("FindNextFileW", code);
    }
    return BuildPageList(std::move(files), CompareNatural);
}

} // namespace iv
