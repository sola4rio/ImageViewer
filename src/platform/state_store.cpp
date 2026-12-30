#include "platform/state_store.h"

#include "platform/folder_reader.h"
#include "platform/text_file.h"
#include "platform/win_error.h"

#include <shlobj_core.h>

#include <condition_variable>
#include <mutex>
#include <thread>

namespace iv {

struct StateStore::Shared {
    std::wstring folder, file;
    std::function<void()> loadedCallback;
    std::chrono::milliseconds retryInterval{};

    std::mutex mutex;
    std::condition_variable wake, finished;
    std::optional<SavedState> loaded;
    std::optional<std::string> pending;
    bool writable = true; // 読めなかったファイルや、新しい版のファイルは上書きしない
    bool closing = false, failing = false, done = false, writing = false;
    uint64_t flushes = 0, attempts = 0; // Flush の回数と、書き込みを試した回数

    SavedState Load()
    {
        std::string text;
        switch (ReadTextFile(file, text)) {
        case ReadStatus::Missing: return {};
        case ReadStatus::Failed: writable = false; return {};
        case ReadStatus::Ok: break;
        }
        ParsedState parsed = ParseState(text);
        if (parsed.status == StateStatus::Newer) writable = false;
        if (parsed.status == StateStatus::Damaged &&
            !MoveFileExW(file.c_str(), JoinPath(folder, L"folders.damaged.txt").c_str(), MOVEFILE_REPLACE_EXISTING))
            writable = (LogFailure("MoveFileExW", GetLastError()), false);
        return std::move(parsed.state);
    }

    bool Write(std::string_view text) const
    {
        if (const int code = SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
            code != ERROR_SUCCESS && code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) {
            LogFailure("SHCreateDirectoryExW", static_cast<DWORD>(code));
            return false;
        }
        return ReplaceTextFile(file, text) == ERROR_SUCCESS;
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
            writing = true;
            lock.unlock();
            const bool ok = Write(text);
            lock.lock();
            writing = false;
            failing = !ok;
            ++attempts;
            finished.notify_all();
            if (ok) continue;
            if (!pending) pending = text;
            if (closing) return;
            wake.wait_for(lock, retryInterval, [this, seen = flushes] { return closing || flushes != seen; });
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

bool StateStore::Flush(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(shared_->mutex);
    Shared& s = *shared_;
    if (!s.pending && !s.writing) return !s.failing;
    const uint64_t target = s.attempts + (s.writing && s.pending ? 2 : 1);
    ++s.flushes;
    s.wake.notify_all();
    s.finished.wait_for(lock, timeout, [&] { return s.attempts >= target || (!s.pending && !s.writing); });
    return !s.pending && !s.writing && !s.failing;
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
