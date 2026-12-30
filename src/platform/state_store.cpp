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
    struct File {
        std::wstring path, damaged; // damaged は、壊れていたときに残す名前
        std::optional<std::string> pending;
        bool writable = true; // 読めなかったファイルや、新しい版のファイルは上書きしない
        bool failing = false;

        bool Waiting() const { return pending && writable; }
    };

    std::wstring folder;
    std::function<void()> loadedCallback;
    std::chrono::milliseconds retryInterval{}, exitTimeout{};

    std::mutex mutex;
    std::condition_variable wake, finished;
    File state, settings, records;
    std::optional<SavedState> loadedState;
    std::optional<Settings> loadedSettings;
    std::optional<std::vector<FolderRecord>> loadedRecords;
    bool removeDamaged = false; // 壊れた記録の控えを消すのを待っている
    bool closing = false, done = false, writing = false;
    uint64_t flushes = 0, attempts = 0; // Flush の回数と、書き込みを試した回数

    // 読めなければ、初期値のまま使う
    template <class Parse>
    static auto Load(File& file, Parse parse)
    {
        decltype(parse(std::string_view())) parsed;
        std::string text;
        const ReadStatus read = ReadTextFile(file.path, text);
        if (read == ReadStatus::Failed) file.writable = false;
        if (read != ReadStatus::Ok) return parsed;
        parsed = parse(text);
        if (parsed.status == StateStatus::Newer) file.writable = false;
        if (parsed.status == StateStatus::Damaged && !MoveFileExW(file.path.c_str(), file.damaged.c_str(), MOVEFILE_REPLACE_EXISTING))
            file.writable = (LogFailure("MoveFileExW", GetLastError()), false);
        return parsed;
    }

    bool Write(const std::wstring& path, std::string_view text) const
    {
        if (const int code = SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
            code != ERROR_SUCCESS && code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) {
            LogFailure("SHCreateDirectoryExW", static_cast<DWORD>(code));
            return false;
        }
        return ReplaceTextFile(path, text) == ERROR_SUCCESS;
    }

    void Run()
    {
        Settings savedSettings = Load(settings, ParseSettings).settings;
        SavedState savedState = Load(state, ParseState).state;
        ParsedRecords savedRecords = Load(records, ParseRecords);
        std::unique_lock lock(mutex);
        if (savedRecords.status == StateStatus::Damaged && !savedRecords.records.empty()) records.pending = FormatRecords(savedRecords.records); // 読めた分を書き直す
        loadedRecords = std::move(savedRecords.records);
        loadedSettings = std::move(savedSettings);
        loadedState = std::move(savedState);
        lock.unlock();
        loadedCallback();
        lock.lock();
        while (true) {
            if (!Waiting()) {
                if (closing) return;
                wake.wait(lock);
                continue;
            }
            writing = true;
            bool ok = true;
            for (File* file : {&settings, &state, &records}) {
                if (!file->Waiting()) continue;
                const std::string text = std::move(*file->pending);
                file->pending.reset();
                lock.unlock();
                const bool written = Write(file->path, text);
                lock.lock();
                file->failing = !written;
                if (!written && !file->pending) file->pending = text;
                ok &= written;
            }
            if (std::exchange(removeDamaged, false)) {
                lock.unlock();
                const bool removed = DeleteFileW(records.damaged.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
                if (!removed) LogFailure("DeleteFileW", GetLastError());
                lock.lock();
                removeDamaged |= !removed;
                ok &= removed;
            }
            writing = false;
            ++attempts;
            finished.notify_all();
            if (ok) continue;
            if (closing) return;
            wake.wait_for(lock, retryInterval, [this, seen = flushes] { return closing || flushes != seen; });
        }
    }

    // mutex を持って呼ぶ
    bool Unsaved() const { return settings.Waiting() || state.Waiting() || records.Waiting(); }
    bool Waiting() const { return Unsaved() || removeDamaged; }
    void Save(File& file, std::string text)
    {
        const std::scoped_lock lock(mutex);
        file.pending = std::move(text);
        wake.notify_all();
    }
};

StateStore::StateStore(std::wstring folder, std::function<void()> loaded, std::chrono::milliseconds retryInterval, std::chrono::milliseconds exitTimeout)
    : shared_(std::make_shared<Shared>())
{
    shared_->state.path = JoinPath(folder, L"folders.txt");
    shared_->state.damaged = JoinPath(folder, L"folders.damaged.txt");
    shared_->settings.path = JoinPath(folder, L"settings.txt");
    shared_->settings.damaged = JoinPath(folder, L"settings.damaged.txt");
    shared_->records.path = JoinPath(folder, L"records.txt");
    shared_->records.damaged = JoinPath(folder, L"records.damaged.txt");
    shared_->folder = std::move(folder);
    shared_->loadedCallback = std::move(loaded);
    shared_->retryInterval = retryInterval;
    shared_->exitTimeout = exitTimeout;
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
    shared_->finished.wait_for(lock, shared_->exitTimeout, [this] { return shared_->done; });
}

std::optional<SavedState> StateStore::TakeLoaded()
{
    const std::scoped_lock lock(shared_->mutex);
    return std::exchange(shared_->loadedState, std::nullopt);
}

std::optional<Settings> StateStore::TakeSettings()
{
    const std::scoped_lock lock(shared_->mutex);
    return std::exchange(shared_->loadedSettings, std::nullopt);
}

std::optional<std::vector<FolderRecord>> StateStore::TakeRecords()
{
    const std::scoped_lock lock(shared_->mutex);
    return std::exchange(shared_->loadedRecords, std::nullopt);
}

void StateStore::Save(const SavedState& state) { shared_->Save(shared_->state, FormatState(state)); }

void StateStore::SaveRecords(const std::vector<FolderRecord>& records) { shared_->Save(shared_->records, FormatRecords(records)); }

void StateStore::SaveSettings(const Settings& settings) { shared_->Save(shared_->settings, FormatSettings(settings)); }

void StateStore::RemoveDamagedRecords()
{
    const std::scoped_lock lock(shared_->mutex);
    shared_->removeDamaged = true;
    shared_->wake.notify_all();
}

bool StateStore::StateFailing() const
{
    const std::scoped_lock lock(shared_->mutex);
    return shared_->state.failing;
}

bool StateStore::SettingsFailing() const
{
    const std::scoped_lock lock(shared_->mutex);
    return shared_->settings.failing;
}

bool StateStore::RecordsFailing() const
{
    const std::scoped_lock lock(shared_->mutex);
    return shared_->records.failing;
}

bool StateStore::Flush(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(shared_->mutex);
    Shared& s = *shared_;
    const auto ok = [&s] { return !s.Unsaved() && !s.writing && !s.state.failing && !s.settings.failing && !s.records.failing; };
    if (!s.Waiting() && !s.writing) return ok();
    const uint64_t target = s.attempts + (s.writing && s.Waiting() ? 2 : 1);
    ++s.flushes;
    s.wake.notify_all();
    s.finished.wait_for(lock, timeout, [&] { return s.attempts >= target || (!s.Waiting() && !s.writing); });
    return ok();
}
Settings ReadSettings(const std::wstring& folder)
{
    std::string text;
    return ReadTextFile(JoinPath(folder, L"settings.txt"), text) == ReadStatus::Ok ? ParseSettings(text).settings : Settings{};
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
