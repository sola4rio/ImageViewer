#include "platform/folder_reader.h"

#include "core/image_format.h"
#include "core/reload_queue.h"
#include "core/utf8.h"
#include "platform/handles.h"
#include "platform/latest_runner.h"
#include "platform/natural_order.h"
#include "platform/pdf_document.h"
#include "platform/win_error.h"

#include <algorithm>
#include <optional>
#include <unordered_map>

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

namespace {

// 中身を1件ずつ visit に渡す。
template <class Visit>
void ForEachEntry(const std::wstring& path, const std::stop_token& stop, Visit&& visit)
{
    const auto fail = [&path](const char* api, DWORD code) {
        LogFailure(api, code, path.c_str());
        throw LoadFailure(ClassifyError(code, GetLocationKind(path)), api);
    };

    const IoCancelScope cancel(stop);
    if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "ReadFolder: stopped");
    WIN32_FIND_DATAW data;
    const UniqueFind find(FindFirstFileExW(JoinPath(ExtendedPath(path), L"*").c_str(), FindExInfoBasic, &data,
                                           FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
    if (!find) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND) return; // 空のドライブには「.」もない
        fail("FindFirstFileExW", code);
    }
    do {
        if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "ReadFolder: stopped");
        visit(data);
    } while (FindNextFileW(find.Get(), &data));
    if (const DWORD code = GetLastError(); code != ERROR_NO_MORE_FILES) fail("FindNextFileW", code);
}

// PDF を開いて、ページ数を調べる。開けないものは、理由を1ページ分のエラーとして残す。保存場所そのものが使えなければ、全体の失敗とする。
// known にあり、大きさと更新日時が同じなら、開かずにそのページ数を使う。
void CountPages(const std::wstring& folder, std::vector<FileEntry>& files, std::span<const PageInfo> known, const std::stop_token& stop)
{
    std::unordered_map<std::string_view, const PageInfo*> counted;
    for (const PageInfo& page : known)
        if (page.pdfPage == 1 && page.pdfPages > 0 && page.error == LoadError::None) counted.emplace(page.name, &page);
    std::optional<bool> external; // PDF がなければ調べない
    for (FileEntry& file : files) {
        if (!IsPdf(file.name)) continue;
        if (!external) external = IsExternalLocation(folder);
        file.direct = !*external && !file.notDownloaded;
        if (const auto it = counted.find(file.name); it != counted.end() && it->second->bytes == file.bytes && it->second->modified == file.modified) {
            file.pdfPages = it->second->pdfPages;
            continue;
        }
        try {
            file.pdfPages = CountPdfPages(JoinPath(folder, ToWide(file.name)), stop);
        } catch (const LoadFailure& e) {
            if (stop.stop_requested() || IsConnectionError(e.Reason())) throw;
            file.error = e.Reason();
        }
    }
}

} // namespace

std::vector<PageInfo> ReadFolder(const std::wstring& path, const std::stop_token& stop) { return ReadFolderAgain(path, {}, stop); }

std::vector<PageInfo> ReadFolderAgain(const std::wstring& path, std::span<const PageInfo> known, const std::stop_token& stop)
{
    std::vector<FileEntry> files;
    ForEachEntry(path, stop, [&files](const WIN32_FIND_DATAW& data) {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return;
        std::string name = ToUtf8(data.cFileName);
        if (!IsSupportedImage(name) && !IsPdf(name)) return;
        constexpr DWORD kRecall = FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE;
        const uint64_t bytes = uint64_t{data.nFileSizeHigh} << 32 | data.nFileSizeLow;
        files.push_back({std::move(name), false, bytes, (data.dwFileAttributes & kRecall) != 0,
                         uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32 | data.ftLastWriteTime.dwLowDateTime,
                         (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && IsReparseTagNameSurrogate(data.dwReserved0)});
    });
    CountPages(path, files, known, stop);
    return BuildPageList(std::move(files), CompareNatural);
}

std::vector<std::wstring> ReadSubfolders(const std::wstring& path, const std::stop_token& stop)
{
    std::vector<std::string> names; // 比較のたびに変換しないよう、CompareNatural と同じ UTF-8 で持つ
    ForEachEntry(path, stop, [&names](const WIN32_FIND_DATAW& data) {
        const std::wstring_view name = data.cFileName;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(data.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) && name != L"." && name != L"..")
            names.push_back(ToUtf8(name));
    });
    std::ranges::sort(names, [](const std::string& a, const std::string& b) { return CompareNatural(a, b) < 0; });
    std::vector<std::wstring> result;
    result.reserve(names.size());
    for (const std::string& name : names) result.push_back(ToWide(name));
    return result;
}

bool FolderExists(const std::wstring& path)
{
    const DWORD attributes = GetFileAttributesW(ExtendedPath(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::string PathKey(std::string_view path)
{
    std::wstring key = ToWide(path);
    if (key.starts_with(L"\\\\?\\UNC\\")) key = L"\\\\" + key.substr(8);
    else if (key.starts_with(L"\\\\?\\")) key = key.substr(4);
    while (key.size() > 1 && key.ends_with(L'\\')) key.pop_back();
    CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
    return ToUtf8(key);
}

std::wstring FolderName(const std::wstring& path)
{
    std::wstring trimmed = path;
    while (trimmed.size() > 1 && trimmed.ends_with(L'\\')) trimmed.pop_back();
    const size_t slash = trimmed.rfind(L'\\');
    if (slash == std::wstring::npos) return path;
    return trimmed.substr(slash + 1);
}

} // namespace iv
