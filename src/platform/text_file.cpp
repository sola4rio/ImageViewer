#include "platform/text_file.h"

#include "platform/handles.h"
#include "platform/win_error.h"

namespace iv {

namespace {

constexpr uint64_t kMaxTextBytes = 64ull << 20;

DWORD Fail(const char* api, const std::wstring& path)
{
    const DWORD code = GetLastError();
    LogFailure(api, code, path.c_str());
    return code == ERROR_SUCCESS ? ERROR_WRITE_FAULT : code;
}

DWORD Write(HANDLE file, const void* data, size_t size, const std::wstring& path)
{
    if (size > MAXDWORD) return ERROR_FILE_TOO_LARGE;
    DWORD written = 0;
    if (!WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr)) return Fail("WriteFile", path);
    return written == size ? ERROR_SUCCESS : ERROR_DISK_FULL;
}

} // namespace

ReadStatus ReadTextFile(const std::wstring& path, std::string& text)
{
    const UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return ReadStatus::Missing;
        LogFailure("CreateFileW", code, path.c_str());
        return ReadStatus::Failed;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.Get(), &size)) return Fail("GetFileSizeEx", path), ReadStatus::Failed;
    if (static_cast<uint64_t>(size.QuadPart) > kMaxTextBytes) return ReadStatus::Ok; // 空の内容は、壊れていると判断される
    text.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    if (!ReadFile(file.Get(), text.data(), static_cast<DWORD>(text.size()), &read, nullptr)) return Fail("ReadFile", path), ReadStatus::Failed;
    text.resize(read);
    return ReadStatus::Ok;
}

DWORD ReplaceTextFile(const std::wstring& path, std::string_view text)
{
    if (text.size() > kMaxTextBytes) return ERROR_FILE_TOO_LARGE;
    const std::wstring temporary = path + L".tmp";
    {
        const UniqueHandle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) return Fail("CreateFileW", temporary);
        if (const DWORD code = Write(file.Get(), text.data(), text.size(), temporary); code != ERROR_SUCCESS) return code;
        if (!FlushFileBuffers(file.Get())) return Fail("FlushFileBuffers", temporary);
    }
    if (ReplaceFileW(path.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr)) return ERROR_SUCCESS;
    if (const DWORD code = GetLastError(); code != ERROR_FILE_NOT_FOUND) {
        LogFailure("ReplaceFileW", code, path.c_str());
        return code;
    }
    return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) ? ERROR_SUCCESS : Fail("MoveFileExW", path);
}

DWORD ExportTextFile(const std::wstring& path, std::string_view text, const std::stop_token& stop)
{
    if (text.size() > kMaxTextBytes) return ERROR_FILE_TOO_LARGE;
    const std::wstring temporary = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L".tmp";
    DWORD code = ERROR_SUCCESS;
    {
        const UniqueHandle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) return Fail("CreateFileW", temporary);
        code = Write(file.Get(), text.data(), text.size(), temporary);
        if (code == ERROR_SUCCESS && !FlushFileBuffers(file.Get())) code = Fail("FlushFileBuffers", temporary);
    }
    if (code == ERROR_SUCCESS && stop.stop_requested()) code = ERROR_CANCELLED;
    if (code == ERROR_SUCCESS && !ReplaceFileW(path.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr)) {
        code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_UNABLE_TO_MOVE_REPLACEMENT) { // 後者は、前のファイルを消した後に、名前を変えられなかった
            const bool removed = code == ERROR_UNABLE_TO_MOVE_REPLACEMENT;
            code = MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) ? ERROR_SUCCESS : Fail("MoveFileExW", path);
            if (code != ERROR_SUCCESS && removed) return code; // 内容が残っているのは、一時ファイルだけ
        } else {
            LogFailure("ReplaceFileW", code, path.c_str());
        }
    }
    if (code != ERROR_SUCCESS && !DeleteFileW(temporary.c_str())) LogFailure("DeleteFileW", GetLastError(), temporary.c_str());
    return code;
}

DWORD AppendTextFile(const std::wstring& path, std::string_view text)
{
    const UniqueHandle file(CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    return file ? Write(file.Get(), text.data(), text.size(), path) : Fail("CreateFileW", path);
}

DWORD WriteNewFile(const std::wstring& path, std::span<const uint8_t> data)
{
    const UniqueHandle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    return file ? Write(file.Get(), data.data(), data.size(), path) : Fail("CreateFileW", path);
}

} // namespace iv
