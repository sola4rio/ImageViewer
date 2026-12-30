#include "platform/state_store.h"

#include "platform/folder_reader.h"
#include "platform/handles.h"
#include "platform/win_error.h"

#include <shlobj_core.h>

#include <condition_variable>
#include <mutex>
#include <thread>

namespace iv {

namespace {

constexpr uint64_t kMaxStateBytes = 64ull << 20;

bool Fail(const char* api)
{
    LogFailure(api, GetLastError());
    return false;
}

bool WriteAll(const std::wstring& path, std::string_view text)
{
    const UniqueHandle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return Fail("CreateFileW");
    DWORD written = 0;
    if (text.size() > kMaxStateBytes) return false;
    if (!WriteFile(file.Get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) || written != text.size()) return Fail("WriteFile");
    return FlushFileBuffers(file.Get()) || Fail("FlushFileBuffers");
}

enum class ReadStatus { Ok, Missing, Failed };

ReadStatus ReadAll(const std::wstring& path, std::string& text)
{
    const UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return ReadStatus::Missing;
        LogFailure("CreateFileW", code);
        return ReadStatus::Failed;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.Get(), &size)) return Fail("GetFileSizeEx"), ReadStatus::Failed;
    if (static_cast<uint64_t>(size.QuadPart) > kMaxStateBytes) return ReadStatus::Ok; // 空の内容は、壊れていると判断される
    text.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    if (!ReadFile(file.Get(), text.data(), static_cast<DWORD>(text.size()), &read, nullptr)) return Fail("ReadFile"), ReadStatus::Failed;
    text.resize(read);
    return ReadStatus::Ok;
}

} // namespace

struct StateStore::Shared {
    std::wstring folder, file;
    std::function<void()> loadedCallback;
    std::chrono::milliseconds retryInterval{};

    std::mutex mutex;
    std::condition_variable wake, finished;
    std::optional<SavedState> loaded;
    std::optional<std::string> pending;
    bool writable = true; // 読めなかったファイルや、新しい版のファイルは上書きしない
    bool closing = false, failing = false, done = false;

    SavedState Load()
    {
        std::string text;
        switch (ReadAll(file, text)) {
        case ReadStatus::Missing: return {};
        case ReadStatus::Failed: writable = false; return {};
        case ReadStatus::Ok: break;
        }
        ParsedState parsed = ParseState(text);
        if (parsed.status == StateStatus::Newer) writable = false;
        if (parsed.status == StateStatus::Damaged &&
            !MoveFileExW(file.c_str(), JoinPath(folder, L"folders.damaged.txt").c_str(), MOVEFILE_REPLACE_EXISTING))
            writable = Fail("MoveFileExW");
        return std::move(parsed.state);
    }

    bool Write(std::string_view text) const
    {
        if (const int code = SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
            code != ERROR_SUCCESS && code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) {
            LogFailure("SHCreateDirectoryExW", static_cast<DWORD>(code));
            return false;
        }
        const std::wstring temporary = file + L".tmp";
        if (!WriteAll(temporary, text)) return false;
        if (ReplaceFileW(file.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr)) return true;
        if (const DWORD code = GetLastError(); code != ERROR_FILE_NOT_FOUND) {
            LogFailure("ReplaceFileW", code);
            return false;
        }
        return MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_WRITE_THROUGH) || Fail("MoveFileExW");
    }

    void Run()
    {
        SavedState state = Load();
        std::unique_lock lock(mutex);
        loaded = std::move(state);
        lock.unlock();
        loadedCallback();
        lock.lock();
        while (true) {
            if (!pending || !writable) {
                if (closing) return;
                wake.wait(lock);
                continue;
            }
            const std::string text = std::move(*pending);
            pending.reset();
            lock.unlock();
            const bool ok = Write(text);
            lock.lock();
            failing = !ok;
            if (ok) continue;
            if (!pending) pending = text;
            if (closing) return;
            wake.wait_for(lock, retryInterval, [this] { return closing; });
        }
    }
};

StateStore::StateStore(std::wstring folder, std::function<void()> loaded, std::chrono::milliseconds retryInterval)
    : shared_(std::make_shared<Shared>())
{
    shared_->file = JoinPath(folder, L"folders.txt");
    shared_->folder = std::move(folder);
    shared_->loadedCallback = std::move(loaded);
    shared_->retryInterval = retryInterval;
    std::thread([shared = shared_] {
        try {
            shared->Run();
        } catch (const std::exception& e) {
            LogFailure(e.what(), 0);
        }
        const std::scoped_lock lock(shared->mutex);
        shared->done = true;
        shared->finished.notify_all();
    }).detach();
}

StateStore::~StateStore()
{
    std::unique_lock lock(shared_->mutex);
    shared_->closing = true;
    shared_->wake.notify_all();
    shared_->finished.wait_for(lock, std::chrono::milliseconds(800), [this] { return shared_->done; });
}

std::optional<SavedState> StateStore::TakeLoaded()
{
    const std::scoped_lock lock(shared_->mutex);
    return std::exchange(shared_->loaded, std::nullopt);
}

void StateStore::Save(const SavedState& state)
{
    std::string text = FormatState(state);
    const std::scoped_lock lock(shared_->mutex);
    shared_->pending = std::move(text);
    shared_->wake.notify_all();
}

bool StateStore::Failing() const
{
    const std::scoped_lock lock(shared_->mutex);
    return shared_->failing;
}

std::wstring DefaultStateFolder()
{
    PWSTR path = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &path);
    std::wstring folder = SUCCEEDED(hr) ? JoinPath(path, L"ImageViewer") : std::wstring();
    CoTaskMemFree(path); // 失敗したときも必要
    if (FAILED(hr)) LogFailure("SHGetKnownFolderPath", static_cast<DWORD>(hr));
    return folder;
}

} // namespace iv
