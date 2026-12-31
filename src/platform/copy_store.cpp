#include "platform/copy_store.h"

#include "core/copy_index.h"
#include "core/copy_plan.h"
#include "core/folder_diff.h"
#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/handles.h"
#include "platform/image_decoder.h"
#include "platform/image_shrinker.h"
#include "platform/latest_runner.h"
#include "platform/location.h"
#include "platform/log.h"
#include "platform/pdf_document.h"
#include "platform/text_file.h"
#include "platform/win_error.h"

#include <objbase.h>
#include <shlobj_core.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace iv {

namespace {

constexpr uint64_t kMaxQueuedBytes = 128ull << 20; // 書き込みを待つ分。先読みの使用量にも数えられている
constexpr uint64_t kHurryBytes = 16ull << 20;     // これよりたまったら、優先度を戻して書く
constexpr size_t kPdfBlock = 1 << 20;             // PDF を複製するとき、一度に読み書きする量
constexpr uint64_t kAccessSeconds = 3600;          // 見た日時を書く間隔
constexpr wchar_t kIndexName[] = L"index.txt";

// パスから、毎回同じになるフォルダー名を作る(FNV-1a)。同じ名前になった別のフォルダーは、記録のパスで見分ける
std::wstring DirectoryName(std::string_view key)
{
    uint64_t hash = 14695981039346656037ull;
    for (const char c : key) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ull;
    std::wstring name(16, L'0');
    for (size_t i = name.size(); i-- > 0; hash >>= 4) name[i] = L"0123456789abcdef"[hash & 15];
    return name;
}

std::wstring CopyName(uint64_t number) { return std::to_wstring(number) + L".img"; }
// 書いている途中の名前
std::wstring TemporaryName(uint64_t number) { return CopyName(number) + L".tmp"; }
bool Matches(const CopyRecord& copy, const PageInfo& page) { return copy.bytes == page.bytes && copy.modified == page.modified; }

std::optional<uint64_t> FreeSpace(const std::wstring& folder)
{
    ULARGE_INTEGER free{};
    if (GetDiskFreeSpaceExW(folder.c_str(), &free, nullptr, nullptr)) return free.QuadPart;
    LogFailure("GetDiskFreeSpaceExW", GetLastError());
    return std::nullopt;
}

uint64_t Now() { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()); }

// 本物のフォルダーなら true。リンクの先にある、関係のないファイルに触れないようにする。
bool IsPlainFolder(const std::wstring& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

// 消えたか、初めからなければ true
bool RemoveFile(const std::wstring& path)
{
    if (DeleteFileW(path.c_str())) return true;
    const DWORD code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
    LogFailure("DeleteFileW", code, path.c_str());
    return false;
}

// ディスクの使用も含めて、優先度を下げる。作ったスレッドだけが使う。
class BackgroundScope {
public:
    BackgroundScope() { Set(true); }
    ~BackgroundScope() { Set(false); }
    void Set(bool background)
    {
        if (active_ == background) return;
        if (SetThreadPriority(GetCurrentThread(), background ? THREAD_MODE_BACKGROUND_BEGIN : THREAD_MODE_BACKGROUND_END)) active_ = background;
        else LogFailure("SetThreadPriority", GetLastError());
    }
    BackgroundScope(const BackgroundScope&) = delete;
    BackgroundScope& operator=(const BackgroundScope&) = delete;

private:
    bool active_ = false;
};

} // namespace

struct CopyStore::Shared {
    // 保存場所から読みながら書いている PDF。記録には先に書いてある
    struct Writing {
        CopyRecord record;
        std::wstring temporary;
        bool cancelled = false; // 書き終えても、複製にしない
    };
    struct Folder {
        std::string path;
        std::wstring directory;
        bool eligible = false, external = false; // 今回の起動で一覧を確かめた。すべてのページが対象
        uint64_t accessed = 0, bytes = 0;
        bool viewed = false; // accessed は、見たか複製し始めた日時。false なら、一覧を確かめただけの仮の値
        PageList pages;
        std::unordered_map<std::string, CopyRecord> copies; // 元のファイルの名前ごと
        std::unordered_map<std::string, Writing> writing;   // 同じく

        // ワーカーだけが使う
        PageList savedPages; // 記録に書いた一覧。まだ書いていなければ null
        uint64_t next = 1;   // 次に使う番号
        bool rewrite = false; // 記録の末尾が途切れたか、消した分が残っている
        bool blocked = false; // 記録を読めないか、新しい版のもの。触らない
    };
    // PDF を書く場所の用意。読み込みのスレッドが待つ
    struct Reservation {
        bool done = false;
        bool cancelled = false; // 待つのをやめた
        std::optional<Writing> place; // 複製できなければ空
    };
    struct Task {
        enum class Kind { Listing, Access, Copy, Remove, Reserve, Finish } kind;
        std::shared_ptr<Folder> folder;
        PageList pages;
        PageInfo page;
        std::shared_ptr<const FileBytes> bytes;
        uint64_t number = 0;
        std::shared_ptr<Reservation> reservation; // Reserve
        Writing written;                          // Finish
        bool complete = false;                    // すべて書けた
        DWORD error = ERROR_SUCCESS;              // 書けなかった理由
    };
    using Clock = std::chrono::steady_clock;

    // 前の複製先を消す途中の状態
    struct OldFolder {
        std::wstring path;
        std::vector<std::wstring> names; // まだ見ていないもの
        bool listed = false, left = false; // 消せずに残ったものがある
    };

    Options options; // 起動後に変わるもの(Settings)は、ワーカーが mutex を持って書き換える
    std::function<void()> notify;
    DiskSpaceGate gate{0, 0}; // ワーカーだけが使う
    Clock::time_point cleanupAt, retryAt;
    std::deque<OldFolder> oldFolders; // 同じくワーカーだけが使う
    // 全削除で消せなかった複製。次のクリーンアップで消し直す。これと clearQueue も、ワーカーだけが使う
    struct Leftover {
        std::shared_ptr<Folder> folder;
        std::vector<uint64_t> numbers;
    };
    std::vector<Leftover> leftovers;
    std::optional<std::vector<std::shared_ptr<Folder>>> clearQueue; // 全削除で、まだ見ていないフォルダー
    std::vector<std::wstring> waitingFolders; // 次のクリーンアップの後で消すもの。使用中などで、消し切れなかったものも入る

    mutable std::mutex mutex;
    std::condition_variable wake, room, finished;
    std::unordered_map<std::string, std::shared_ptr<Folder>> folders; // PathKey ごと
    std::unordered_set<std::string> paused; // 全削除の後、まだ開き直していないフォルダー。複製も記録も作らない
    std::vector<std::string> loadedKeys;
    std::unordered_map<std::string, int> ratings; // 評価を付けたものだけ
    std::string viewing; // 最後に開いたフォルダー
    std::unordered_set<std::string> viewedEarly; // 記録を読み終える前に見たフォルダー
    std::optional<Settings> settings; // まだ反映していないもの
    std::vector<std::wstring> cleared;
    std::deque<Task> tasks;
    uint64_t queuedBytes = 0;
    Status status = Status::Ok;
    bool loaded = false, busy = false, closing = false, done = false;
    bool counting = true; // 記録を読んでいる
    bool clearing = false, cancelClear = false, clearFailed = false;
    size_t clearLeft = 0;

    // ---- どのスレッドからも呼ぶ

    std::shared_ptr<Folder> Find(const std::string& key) const // mutex を持って呼ぶ
    {
        const auto it = folders.find(key);
        return it == folders.end() ? nullptr : it->second;
    }
    std::optional<CopyRecord> FindRecord(const std::string& key, const std::string& name, std::wstring& file) const
    {
        const std::scoped_lock lock(mutex);
        const std::shared_ptr<Folder> folder = Find(key);
        if (!folder) return std::nullopt;
        const auto it = folder->copies.find(name);
        if (it == folder->copies.end()) return std::nullopt;
        file = JoinPath(folder->directory, CopyName(it->second.number));
        return it->second;
    }
    bool HasCopy(const Folder& folder, const PageInfo& page) const
    {
        const std::scoped_lock lock(mutex);
        const auto it = folder.copies.find(page.name);
        return it != folder.copies.end() && Matches(it->second, page);
    }
    // 作り直さなくてよい複製がある。縮小をやめるか、大きさを広げた後は、元の画像を読む機会があれば、縮小版を置き換える。
    // 縮小版の大きさをまだ調べていなければ false。mutex を持って呼ぶ
    bool HasCurrentCopy(const Folder& folder, const PageInfo& page) const
    {
        const auto it = folder.copies.find(page.name);
        if (it == folder.copies.end() || !Matches(it->second, page)) return false;
        const CopyRecord& copy = it->second;
        if (!copy.original.width) return true;
        const Size wanted = Fit(copy.original, options.shrinkSize);
        return options.shrink && copy.shrunk.width >= wanted.width && copy.shrunk.height >= wanted.height;
    }
    void Push(Task task) // mutex を持って呼ぶ
    {
        tasks.push_back(std::move(task));
        wake.notify_all();
    }
    void OnViewed(const std::string& key) // mutex を持って呼ぶ
    {
        viewing = key;
        if (!loaded) viewedEarly.insert(key); // まだ、どのフォルダーの記録があるか分からない
        else if (const auto folder = Find(key)) Push({Task::Kind::Access, folder});
    }
    void OnLoaded(const std::string& key, const PageInfo& page, std::shared_ptr<const FileBytes> bytes)
    {
        if (bytes->size() != page.bytes) return; // 一覧を取った後に変わった。次の確認で気づく
        std::unique_lock lock(mutex);
        if (!options.enabled) return;
        const auto full = [&] { return queuedBytes > 0 && queuedBytes + page.bytes > kMaxQueuedBytes; };
        // 保存場所のほうが速い。先のページの読み込みを少し待たせ、複製できないページを残さない
        if (full()) room.wait_for(lock, options.roomTimeout, [&] { return closing || status != Status::Ok || !full(); });
        const std::shared_ptr<Folder> folder = Find(key);
        if (!CanCopy(key, folder, page)) return;

        if (HasCurrentCopy(*folder, page)) return;
        if (full()) return; // 書き込みが進まない。次に読んだときに複製する
        queuedBytes += page.bytes;
        Push({Task::Kind::Copy, folder, nullptr, page, std::move(bytes)});
    }

    // 複製を作ってよいフォルダー。mutex を持って呼ぶ
    bool CanCopy(const std::string& key, const std::shared_ptr<Folder>& folder, const PageInfo& page) const
    {
        return !closing && !clearing && !paused.contains(key) && options.enabled && status == Status::Ok && folder && folder->eligible && (folder->external || page.notDownloaded);
    }
    PdfSource OpenCopy(const std::string& key, const PageInfo& page) const
    {
        std::wstring file;
        const auto record = FindRecord(key, page.name, file);
        if (!record || !Matches(*record, page)) throw LoadFailure(LoadError::NotFound, "copy: no record");
        PdfSource source = OpenPdfFile(file);
        if (source.size != record->stored) throw LoadFailure(LoadError::ReadFailed, "copy: size");
        return source;
    }
    // PDF を保存場所から読みながら複製に書き、書いたものを開く。読み込みのスレッドが呼ぶ。複製できなければ空を返す
    std::optional<PdfSource> CopyPdf(const std::wstring& path, const PageInfo& page, const std::stop_token& stop, std::atomic<uint64_t>& progress)
    {
        const std::string key = PathKey(ToUtf8(path));
        std::shared_ptr<Folder> folder;
        Writing place;
        {
            std::unique_lock lock(mutex);
            folder = Find(key);
            if (!CanCopy(key, folder, page) || folder->writing.contains(page.name)) return std::nullopt;
            if (HasCurrentCopy(*folder, page)) { // 読むと決めた後に、複製ができた
                lock.unlock();
                return OpenCopy(key, page);
            }
            const auto reservation = std::make_shared<Reservation>();
            Task task{Task::Kind::Reserve, folder};
            task.page = page;
            task.reservation = reservation;
            tasks.push_front(std::move(task)); // 表示が待っているので、ほかの書き込みより先に済ませる
            wake.notify_all();
            room.wait_for(lock, options.roomTimeout, [&] { return closing || reservation->done; });
            reservation->cancelled = !reservation->done;
            if (!reservation->done || !reservation->place) return std::nullopt;
            place = *reservation->place;
        }

        // どう終わっても、ワーカーに伝える
        struct Finisher {
            Shared& shared;
            Task task;
            ~Finisher()
            {
                if (!task.complete) RemoveFile(task.written.temporary);
                Guard([&] {
                    const std::scoped_lock lock(shared.mutex);
                    if (shared.closing) return; // 記録に残っているので、次の起動で消す
                    shared.tasks.push_front(std::move(task));
                    shared.wake.notify_all();
                });
            }
        } finisher{*this, {Task::Kind::Finish, folder}};
        finisher.task.written = place;

        const std::wstring source = JoinPath(path, ToWide(page.name));
        const auto failRead = [&source](const char* api, DWORD code) {
            LogFailure(api, code, source.c_str());
            throw LoadFailure(ClassifyError(code, GetLocationKind(source)), api);
        };
        const auto failWrite = [&](const char* api, DWORD code) {
            LogFailure(api, code, place.temporary.c_str());
            finisher.task.error = code == ERROR_SUCCESS ? ERROR_WRITE_FAULT : code;
            return std::nullopt;
        };
        {
            const IoCancelScope cancel(stop);
            const auto checkStop = [&stop] {
                if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "CopyPdf: stopped");
            };
            checkStop();
            const UniqueHandle from(CreateFileW(ExtendedPath(source).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                                OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
            if (!from) failRead("CreateFileW", GetLastError());
            LARGE_INTEGER length{};
            if (!GetFileSizeEx(from.Get(), &length)) failRead("GetFileSizeEx", GetLastError());
            if (static_cast<uint64_t>(length.QuadPart) != page.bytes) return std::nullopt; // 一覧を取った後に変わった。次の確認で気づく
            const UniqueHandle to(CreateFileW(place.temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!to) return failWrite("CreateFileW", GetLastError());
            FileBytes block(kPdfBlock);
            for (uint64_t copied = 0; copied < page.bytes;) {
                checkStop();
                const auto want = static_cast<DWORD>(std::min<uint64_t>(block.size(), page.bytes - copied));
                DWORD read = 0, written = 0;
                if (!ReadFile(from.Get(), block.data(), want, &read, nullptr)) failRead("ReadFile", GetLastError());
                if (read == 0) failRead("ReadFile", ERROR_HANDLE_EOF);
                if (!WriteFile(to.Get(), block.data(), read, &written, nullptr)) {
                    const DWORD code = GetLastError();
                    checkStop();
                    return failWrite("WriteFile", code);
                }
                if (written != read) return failWrite("WriteFile", ERROR_DISK_FULL);
                copied += read;
                progress = copied;
                if (options.copying) options.copying(copied);
            }
        }
        PdfSource pdf = OpenPdfFile(place.temporary); // 開いたままで、名前の変更も削除もできる
        finisher.task.complete = true;
        return pdf;
    }
    void OnBadCopy(const std::string& key, const std::string& name)
    {
        const std::scoped_lock lock(mutex);
        const std::shared_ptr<Folder> folder = Find(key);
        if (!folder) return;
        const auto it = folder->copies.find(name);
        if (it == folder->copies.end()) return;
        Task task{Task::Kind::Remove, folder};
        task.number = it->second.number;
        folder->bytes -= std::min(folder->bytes, it->second.stored);
        folder->copies.erase(it);
        Push(std::move(task));
    }

    // ---- ここから下はワーカーだけが呼ぶ

    bool Closing() const
    {
        const std::scoped_lock lock(mutex);
        return closing;
    }
    void SetStatus(Status next)
    {
        retryAt = Clock::now() + options.retryInterval;
        {
            const std::scoped_lock lock(mutex);
            if (status == next) return;
            status = next;
        }
        LogEvent(next == Status::Ok ? "copies: resumed" : next == Status::LowSpace ? "copies: stopped, low disk space" : "copies: stopped, folder unavailable");
        room.notify_all();
        notify();
    }
    // 複製先の失敗。空き不足と、それ以外を分ける
    void OnWriteFailure(DWORD code)
    {
        SetStatus(code == ERROR_DISK_FULL || code == ERROR_HANDLE_DISK_FULL || code == ERROR_DISK_QUOTA_EXCEEDED ? Status::LowSpace : Status::Unavailable);
    }

    // 1つのフォルダーの記録を読み、複製があることを確かめる。
    void LoadFolder(const std::wstring& name)
    {
        const std::wstring directory = JoinPath(options.folder, name), file = JoinPath(directory, kIndexName);
        if (!IsPlainFolder(directory)) return;
        std::string text;
        const ReadStatus read = ReadTextFile(file, text);
        if (read == ReadStatus::Missing) return;
        ParsedIndex parsed;
        if (read == ReadStatus::Ok) parsed = ParseIndex(text);
        const std::string key = PathKey(parsed.index.path);
        if (read == ReadStatus::Ok && parsed.status == StateStatus::Damaged) { // 別名で残し、次に開いたときに複製し直す
            if (!MoveFileExW(file.c_str(), JoinPath(directory, L"index.damaged.txt").c_str(), MOVEFILE_REPLACE_EXISTING)) LogFailure("MoveFileExW", GetLastError());
            return;
        }
        if (parsed.status != StateStatus::Ok || DirectoryName(key) != name) return; // 書く前に、WriteIndex がもう一度確かめる

        std::unordered_map<std::wstring, uint64_t> sizes;
        ForEachFile(directory, [&](const WIN32_FIND_DATAW& data) { sizes.emplace(data.cFileName, uint64_t{data.nFileSizeHigh} << 32 | data.nFileSizeLow); });
        CopyIndex& index = parsed.index;
        std::unordered_map<std::string, CopyRecord> copies;
        uint64_t bytes = 0, next = 1;
        bool rewrite = parsed.torn;
        for (CopyRecord& copy : index.copies) {
            next = std::max(next, copy.number + 1);
            const std::wstring image = CopyName(copy.number);
            if (const std::wstring temporary = TemporaryName(copy.number); sizes.contains(temporary)) RemoveFile(JoinPath(directory, temporary)); // 書いている途中で終わった
            const auto size = sizes.find(image);
            const bool usable = size != sizes.end() && size->second == copy.stored;
            if (!usable || copies.contains(copy.name)) {
                rewrite = true;
                if (size != sizes.end()) RemoveFile(JoinPath(directory, image));
                continue;
            }
            bytes += copy.stored;
            copies.emplace(copy.name, std::move(copy));
        }

        auto folder = std::make_shared<Folder>();
        folder->path = index.path;
        folder->directory = directory;
        folder->accessed = index.accessed;
        folder->viewed = true;
        folder->bytes = bytes;
        folder->copies = std::move(copies);
        folder->pages = folder->savedPages = std::make_shared<const std::vector<PageInfo>>(std::move(index.pages));
        folder->next = next;
        folder->rewrite = rewrite;
        bool first = false;
        {
            const std::scoped_lock lock(mutex);
            if (const std::shared_ptr<Folder> opened = Find(key)) { // 読み終える前に、保存場所で確かめた一覧がある
                opened->accessed = opened->viewed ? std::max(opened->accessed, folder->accessed) : folder->accessed;
                opened->viewed = true;
                opened->bytes = folder->bytes;
                opened->copies = std::move(folder->copies);
                opened->savedPages = folder->savedPages;
                opened->next = folder->next;
                opened->rewrite = folder->rewrite;
            } else {
                folders.emplace(key, std::move(folder));
            }
            first = loadedKeys.empty();
            loadedKeys.push_back(key);
        }
        if (first) notify();
    }

    template <class Visit>
    static void ForEachFile(const std::wstring& folder, Visit&& visit)
    {
        WIN32_FIND_DATAW data;
        const UniqueFind find(FindFirstFileExW(JoinPath(ExtendedPath(folder), L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
        if (!find) return;
        do visit(data);
        while (FindNextFileW(find.Get(), &data));
    }

    // 複製を入れるフォルダーの名前
    static std::vector<std::wstring> CopyDirectories(const std::wstring& root)
    {
        std::vector<std::wstring> names;
        ForEachFile(root, [&](const WIN32_FIND_DATAW& data) {
            const std::wstring_view name = data.cFileName;
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && name.size() == 16 && name.find_first_not_of(L"0123456789abcdef") == std::wstring_view::npos)
                names.emplace_back(name);
        });
        return names;
    }

    void Load()
    {
        for (const std::wstring& name : CopyDirectories(options.folder)) {
            if (Closing()) return;
            try {
                LoadFolder(name);
            } catch (const std::exception& e) { // このフォルダーの複製は使わない
                LogFailure(e.what(), 0);
            }
        }
    }

    bool WriteIndex(Folder& folder)
    {
        CopyIndex index;
        {
            const std::scoped_lock lock(mutex);
            index = {folder.path, folder.accessed, folder.pages ? *folder.pages : std::vector<PageInfo>(), {}};
            index.copies.reserve(folder.copies.size());
            for (const auto& [name, copy] : folder.copies) index.copies.push_back(copy);
            for (const auto& [name, writing] : folder.writing) index.copies.push_back(writing.record); // 途中で終わったら、次の起動で消せるように
        }
        if (const int code = SHCreateDirectoryExW(nullptr, folder.directory.c_str(), nullptr);
            code != ERROR_SUCCESS && code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) {
            LogFailure("SHCreateDirectoryExW", static_cast<DWORD>(code));
            return OnWriteFailure(static_cast<DWORD>(code)), false;
        }
        if (!IsPlainFolder(folder.directory)) return folder.blocked = true, false;
        const std::wstring file = JoinPath(folder.directory, kIndexName);
        if (!folder.savedPages) { // 初めて書く。読めなかった記録や、番号の重なるファイルを壊さない
            std::string text;
            const ReadStatus read = ReadTextFile(file, text);
            if (read != ReadStatus::Missing && ParseIndex(text).status != StateStatus::Damaged) return folder.blocked = true, false;
            ForEachFile(folder.directory, [&](const WIN32_FIND_DATAW& data) { folder.next = std::max(folder.next, wcstoull(data.cFileName, nullptr, 10) + 1); });
        }
        if (const DWORD code = ReplaceTextFile(file, FormatIndex(index)); code != ERROR_SUCCESS) return OnWriteFailure(code), false;
        const std::scoped_lock lock(mutex);
        folder.savedPages = folder.pages;
        folder.rewrite = false;
        return true;
    }
    // 記録に1行足す。全体を書き直す必要があれば、先に書き直す
    bool Append(Folder& folder, const std::string& line)
    {
        if (folder.blocked || ((!folder.savedPages || folder.rewrite) && !WriteIndex(folder))) return false;
        const DWORD code = AppendTextFile(JoinPath(folder.directory, kIndexName), line);
        if (code == ERROR_SUCCESS) return true;
        folder.rewrite = true;
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) folder.savedPages = nullptr; // 外から消された
        OnWriteFailure(code);
        return false;
    }

    void SaveListing(Folder& folder, const PageList& pages)
    {
        std::vector<uint64_t> obsolete;
        bool copying = false;
        {
            const std::scoped_lock lock(mutex);
            if (folder.pages != pages) return; // もっと新しいものが、後で来る
            copying = options.enabled && !paused.contains(PathKey(folder.path));
            std::unordered_map<std::string_view, const PageInfo*> known;
            known.reserve(pages->size());
            for (const PageInfo& page : *pages) known.emplace(page.name, &page);
            std::erase_if(folder.copies, [&](const auto& item) {
                const auto it = known.find(item.first);
                if (it != known.end() && Matches(item.second, *it->second)) return false;
                obsolete.push_back(item.second.number);
                folder.bytes -= std::min(folder.bytes, item.second.stored);
                return true;
            });
            for (auto& [name, writing] : folder.writing) {
                const auto it = known.find(name);
                writing.cancelled |= it == known.end() || !Matches(writing.record, *it->second);
            }
        }
        if (folder.blocked || (!copying && !folder.savedPages)) return; // 複製しないなら、記録も作らない
        if (obsolete.empty() && !folder.rewrite && folder.savedPages && CompareFolders(*folder.savedPages, *pages).same) return;
        // 先に記録から外すと、消す前に止まったときに、記録にないファイルが残る。
        for (const uint64_t number : obsolete) RemoveFile(JoinPath(folder.directory, CopyName(number)));
        WriteIndex(folder);
    }

    void SaveAccess(Folder& folder)
    {
        const uint64_t now = options.now();
        {
            const std::scoped_lock lock(mutex);
            folder.viewed = true;
            if (folder.accessed <= now && now - folder.accessed < kAccessSeconds) return;
            folder.accessed = now;
        }
        if (folder.savedPages) Append(folder, FormatAccess(now));
    }

    // need は、大きなファイルを書くときに渡す。書いた後も、空きの下限を割らないことを確かめる
    bool HasSpace(uint64_t need = 0)
    {
        const std::optional<uint64_t> free = options.freeSpace(options.folder);
        if (!free) return SetStatus(Status::Unavailable), false;
        if (!gate.Update(*free)) return SetStatus(Status::LowSpace), false;
        return need == 0 || (*free > options.lowSpace && *free - options.lowSpace >= need);
    }

    // 前の起動で作った縮小版の大きさを調べて、覚える。記録には、元の画像の大きさしかない
    void MeasureShrunk(Folder& folder, const PageInfo& page)
    {
        uint64_t number = 0;
        {
            const std::scoped_lock lock(mutex);
            const auto it = folder.copies.find(page.name);
            if (!options.shrink || it == folder.copies.end() || !it->second.original.width || it->second.shrunk.width) return;
            number = it->second.number;
        }
        try {
            const Size size = MeasureImage(ReadImageFile(JoinPath(folder.directory, CopyName(number)), {}));
            const std::scoped_lock lock(mutex);
            const auto it = folder.copies.find(page.name);
            if (it != folder.copies.end() && it->second.number == number) it->second.shrunk = size;
        } catch (const LoadFailure&) { // 使えない複製なので、作り直す
        }
    }

    void Copy(const std::shared_ptr<Folder>& folder, const PageInfo& page, const FileBytes& bytes)
    {
        MeasureShrunk(*folder, page);
        {
            const std::scoped_lock lock(mutex);
            if (!options.enabled || status != Status::Ok || folder->blocked || !folder->pages) return;
            if (HasCurrentCopy(*folder, page)) return;
        }
        if (!folder->savedPages && !WriteIndex(*folder)) return; // 複製先のフォルダーも作る
        if (!HasSpace()) return;

        ShrunkImage shrunk; // 縮小しなければ、空のまま
        if (options.shrink) {
            try {
                if (std::optional<ShrunkImage> result = ShrinkImage(bytes, options.shrinkSize)) shrunk = std::move(*result);
            } catch (const LoadFailure&) { // そのまま複製する
            }
        }
        const FileBytes& data = shrunk.bytes.empty() ? bytes : shrunk.bytes;
        if (!MakeRoom(folder, data.size())) return;
        StartRetention(*folder);


        const CopyRecord record{folder->next, page.name, page.bytes, page.modified, data.size(), shrunk.original,
                                shrunk.original.width ? Fit(shrunk.original, options.shrinkSize) : Size{}};
        // 先に記録する。書いている途中で止まっても、記録にないファイルは残らない。
        if (!Append(*folder, FormatCopy(record))) return;
        ++folder->next;
        const std::wstring file = JoinPath(folder->directory, CopyName(record.number)), temporary = file + L".tmp";
        DWORD code = WriteNewFile(temporary, data);
        if (code == ERROR_SUCCESS && !MoveFileExW(temporary.c_str(), file.c_str(), 0)) {
            code = GetLastError();
            LogFailure("MoveFileExW", code);
        }
        if (code != ERROR_SUCCESS) {
            RemoveFile(temporary);
            folder->rewrite = true;
            return OnWriteFailure(code);
        }
        Store(*folder, record);
    }
    // 見る前の先読みでも、最初の複製から期限を数える。2枚目からは延ばさない
    void StartRetention(Folder& folder)
    {
        {
            const std::scoped_lock lock(mutex);
            if (!folder.copies.empty()) return;
        }
        SaveAccess(folder);
    }
    // 書き終えた複製を使い始める。同じファイルの前の複製は消す
    void Store(Folder& folder, const CopyRecord& record)
    {
        std::optional<uint64_t> replaced;
        {
            const std::scoped_lock lock(mutex);
            CopyRecord& stored = folder.copies[record.name];
            if (stored.number) {
                replaced = stored.number;
                folder.bytes -= std::min(folder.bytes, stored.stored);
            }
            stored = record;
            folder.bytes += record.stored;
        }
        if (replaced) {
            RemoveFile(JoinPath(folder.directory, CopyName(*replaced)));
            folder.rewrite = true;
        }
    }

    // PDF を書く場所を用意し、先に記録する
    std::optional<Writing> Reserve(const std::shared_ptr<Folder>& folder, const PageInfo& page, const Reservation& reservation)
    {
        {
            const std::scoped_lock lock(mutex);
            if (reservation.cancelled || !CanCopy(PathKey(folder->path), folder, page) || folder->blocked || !folder->pages) return std::nullopt;
        }
        if (!folder->savedPages && !WriteIndex(*folder)) return std::nullopt;
        if (!HasSpace(page.bytes) || !MakeRoom(folder, page.bytes)) return std::nullopt;
        StartRetention(*folder);
        Writing writing{{folder->next, page.name, page.bytes, page.modified, page.bytes, {}, {}}, JoinPath(folder->directory, TemporaryName(folder->next))};
        if (!Append(*folder, FormatCopy(writing.record))) return std::nullopt;
        ++folder->next;
        const std::scoped_lock lock(mutex);
        if (reservation.cancelled) return folder->rewrite = true, std::nullopt;
        folder->writing.emplace(page.name, writing);
        return writing;
    }
    // PDF を書き終えたか、途中でやめた
    void Finish(const std::shared_ptr<Folder>& folder, const Task& task)
    {
        const Writing& written = task.written;
        bool known = false, wanted = false, emptied = false;
        {
            const std::scoped_lock lock(mutex);
            const auto it = folder->writing.find(written.record.name);
            known = it != folder->writing.end() && it->second.temporary == written.temporary; // 複製先を変えると、なくなる
            wanted = known && task.complete && !it->second.cancelled;
            emptied = paused.contains(PathKey(folder->path));
        }
        DWORD code = task.error;
        const bool stored = wanted && MoveFileExW(written.temporary.c_str(), JoinPath(folder->directory, CopyName(written.record.number)).c_str(), 0);
        if (wanted && !stored) {
            code = GetLastError();
            LogFailure("MoveFileExW", code);
        }
        if (stored) Store(*folder, written.record);
        else RemoveFile(written.temporary); // 表示に使っている間でも消せる
        if (known) {
            const std::scoped_lock lock(mutex);
            folder->writing.erase(written.record.name);
            folder->rewrite |= !stored;
        }
        if (known && !stored && emptied) FinishRemoval(*folder, true); // 全削除の間に書いていた分
        if (code != ERROR_SUCCESS) OnWriteFailure(code);
    }

    std::vector<std::shared_ptr<Folder>> Usage(std::vector<CopyUsage>& usage) const
    {
        const std::scoped_lock lock(mutex);
        std::vector<std::shared_ptr<Folder>> list;
        list.reserve(folders.size());
        usage.reserve(folders.size());
        for (const auto& [key, folder] : folders) {
            if (folder->copies.empty() && !folder->savedPages) continue;
            list.push_back(folder);
            const auto rating = ratings.find(key);
            usage.push_back({folder->accessed, folder->bytes, rating == ratings.end() ? 0 : rating->second, key == viewing});
        }
        return list;
    }

    bool MakeRoom(const std::shared_ptr<Folder>& folder, uint64_t need)
    {
        {
            const std::scoped_lock lock(mutex);
            for (const auto& [key, other] : folders)
                for (const auto& [name, writing] : other->writing) need += writing.record.stored; // これから増える分
        }
        if (Bytes() + need <= options.capacity) return true;
        std::vector<CopyUsage> usage;
        const auto list = Usage(usage);
        const auto self = std::ranges::find(list, folder);
        if (self == list.end()) return false;
        const auto steps = PlanRoom(usage, static_cast<size_t>(self - list.begin()), need, options.capacity);
        if (!steps) return false;
        for (const CleanupStep& step : *steps) Shrink(*list[step.folder], step.bytes);
        return Bytes() + need <= options.capacity; // 使用中で消せないものがあれば、複製しない
    }

    // 少なくとも bytes の分だけ、複製を消す。CleanupStep::kAll なら、記録も消す。
    void Shrink(Folder& folder, uint64_t bytes)
    {
        if (folder.blocked || !IsPlainFolder(folder.directory)) return;
        std::vector<CopyRecord> copies;
        {
            const std::scoped_lock lock(mutex);
            for (const auto& [name, copy] : folder.copies) copies.push_back(copy);
        }
        std::ranges::sort(copies, {}, &CopyRecord::number); // 古いものから
        uint64_t removed = 0;
        for (const CopyRecord& copy : copies) {
            if (removed >= bytes || Closing()) break;
            if (RemoveCopy(folder, copy)) removed += copy.stored;
        }
        FinishRemoval(folder, bytes == CleanupStep::kAll);
    }
    // 消せなければ、使えるまま残して false
    bool RemoveCopy(Folder& folder, const CopyRecord& copy)
    {
        {
            // 先に使えなくしてから消す。消せなければ戻す
            const std::scoped_lock lock(mutex);
            folder.copies.erase(copy.name);
            folder.bytes -= std::min(folder.bytes, copy.stored);
        }
        folder.rewrite = true;
        if (RemoveFile(JoinPath(folder.directory, CopyName(copy.number)))) return true;
        const std::scoped_lock lock(mutex);
        folder.copies.emplace(copy.name, copy);
        folder.bytes += copy.stored;
        return false;
    }
    // 消した分を記録から除く。all で、複製が残っていなければ、記録も消す
    void FinishRemoval(Folder& folder, bool all)
    {
        bool empty = false;
        {
            const std::scoped_lock lock(mutex);
            empty = folder.copies.empty() && folder.writing.empty();
        }
        if (all && empty) {
            if (!RemoveFile(JoinPath(folder.directory, kIndexName))) return;
            if (!RemoveDirectoryW(folder.directory.c_str())) LogFailure("RemoveDirectoryW", GetLastError()); // ほかのファイルがあれば残る
            const std::scoped_lock lock(mutex);
            folder.savedPages = nullptr; // 次に複製するときに、作り直す
            folder.rewrite = false;
            if (!folder.eligible) folders.erase(PathKey(folder.path));
        } else if (folder.rewrite) {
            WriteIndex(folder);
        }
    }

    bool ClearStopped() const
    {
        const std::scoped_lock lock(mutex);
        return closing || cancelClear;
    }
    void EndClearing(bool failed)
    {
        clearQueue.reset();
        const std::scoped_lock lock(mutex);
        clearing = false;
        clearFailed = failed;
    }
    // 全削除を、1つのフォルダーの分だけ進める。
    void ClearNext()
    {
        if (!clearQueue) {
            leftovers.clear();
            std::vector<CopyUsage> usage;
            clearQueue = Usage(usage);
        }
        if (clearQueue->empty() || ClearStopped()) return EndClearing(false);
        const std::shared_ptr<Folder> folder = std::move(clearQueue->back());
        clearQueue->pop_back();
        std::vector<CopyRecord> copies;
        {
            const std::scoped_lock lock(mutex);
            for (const auto& [name, copy] : folder->copies) copies.push_back(copy);
        }
        if (copies.empty() && !folder->savedPages) return; // 待つ間に、クリーンアップで消えた
        // リンクの先には触れない。取り外したドライブでは、ファイルがなくても、消えたとはみなさない
        const bool reachable = !folder->blocked && (IsPlainFolder(folder->directory) ||
                                                    (DriveExists(PlainPath(options.folder)) && GetFileAttributesW(folder->directory.c_str()) == INVALID_FILE_ATTRIBUTES));
        Leftover left{folder, {}};
        for (const CopyRecord& copy : copies) {
            if (ClearStopped()) break;
            if (reachable && RemoveCopy(*folder, copy)) continue;
            left.numbers.push_back(copy.number);
            const std::scoped_lock lock(mutex);
            ++clearLeft;
        }
        if (reachable) FinishRemoval(*folder, true);
        if (!left.numbers.empty()) leftovers.push_back(std::move(left));
    }
    // 全削除で消せなかった分だけを、消し直す。その後に作った複製は残す
    void RetryLeftovers()
    {
        for (Leftover& left : std::exchange(leftovers, {})) {
            Folder& folder = *left.folder;
            if (folder.blocked || !IsPlainFolder(folder.directory)) {
                leftovers.push_back(std::move(left));
                continue;
            }
            std::vector<CopyRecord> copies;
            {
                const std::scoped_lock lock(mutex);
                for (const auto& [name, copy] : folder.copies)
                    if (std::ranges::find(left.numbers, copy.number) != left.numbers.end()) copies.push_back(copy);
            }
            if (copies.empty()) continue;
            left.numbers.clear();
            for (const CopyRecord& copy : copies)
                if (Closing() || !RemoveCopy(folder, copy)) left.numbers.push_back(copy.number);
            FinishRemoval(folder, true);
            if (!left.numbers.empty()) leftovers.push_back(std::move(left));
        }
    }

    void Cleanup()
    {
        RetryLeftovers();
        for (std::wstring& path : waitingFolders) oldFolders.push_back({std::move(path), {}});
        waitingFolders.clear();
        std::vector<CopyUsage> usage;
        const auto list = Usage(usage);
        for (const CleanupStep& step : PlanCleanup(usage, options.now(), static_cast<uint64_t>(options.keep.count()), options.capacity, options.keepRating)) {
            if (Closing()) return;
            if (HasWork()) { // 多く消すときも、複製と設定の変更を待たせない
                cleanupAt = Clock::now();
                return;
            }
            Shrink(*list[step.folder], step.bytes);
        }
    }

    bool HasWork() const
    {
        const std::scoped_lock lock(mutex);
        return settings || !tasks.empty();
    }

    // 設定の変更を反映する。
    void Apply(Settings next)
    {
        const bool moved = PathKey(ToUtf8(next.folder)) != PathKey(ToUtf8(options.folder));
        bool changed = false;
        {
            const std::scoped_lock lock(mutex);
            const bool switched = next.enabled != options.enabled, resumed = switched && next.enabled;
            options.enabled = next.enabled;
            options.capacity = next.capacity;
            options.keep = next.keep;
            options.keepRating = next.keepRating;
            options.shrink = next.shrink;
            options.shrinkSize = next.shrinkSize;
            if (moved) {
                options.folder = ExtendedPath(next.folder);
                std::erase_if(tasks, [](const Task& task) { return task.kind == Task::Kind::Remove; }); // 前の場所の番号
                for (const auto& [key, folder] : folders) {
                    folder->directory = JoinPath(options.folder, DirectoryName(key));
                    folder->copies.clear();
                    folder->writing.clear();
                    folder->bytes = 0;
                    folder->savedPages = nullptr;
                    folder->next = 1;
                    folder->rewrite = folder->blocked = false;
                }
                std::erase_if(folders, [](const auto& item) { return !item.second->eligible; });
                changed = status != Status::Ok;
                status = Status::Ok;
                paused.clear();
                clearing = false; // 前の場所の分は、oldFolders として消す
                gate = DiskSpaceGate(options.lowSpace, options.enoughSpace);
            }
            if (resumed) retryAt = Clock::now();
            changed |= switched && status != Status::Ok;
        }
        if (moved) {
            clearQueue.reset();
            leftovers.clear();
        }
        oldFolders.clear();
        waitingFolders = std::move(next.oldFolders);
        if (changed) notify();
        if (!loaded) return; // この後で、記録を読む
        if (moved) Load();
        const std::scoped_lock lock(mutex);
        for (const auto& [key, folder] : folders)
            if (folder->eligible) Push({Task::Kind::Listing, folder, folder->pages});
        cleanupAt = Clock::now();
    }

    void ApplyWaiting()
    {
        std::optional<Settings> next;
        {
            const std::scoped_lock lock(mutex);
            next.swap(settings);
        }
        if (next) Apply(std::move(*next));
    }

    // \\?\ を付ける前の形
    static std::wstring PlainPath(const std::wstring& path) { return path.starts_with(L"\\\\?\\") ? path.substr(4) : path; }

    static bool DriveExists(const std::wstring& path)
    {
        return path.size() < 2 || path[1] != L':' || GetFileAttributesW((path.substr(0, 2) + L'\\').c_str()) != INVALID_FILE_ATTRIBUTES;
    }

    static bool SameFolder(const std::wstring& a, const std::wstring& b)
    {
        const auto identify = [](const std::wstring& path, BY_HANDLE_FILE_INFORMATION& info) {
            const UniqueHandle folder(CreateFileW(ExtendedPath(path).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                                  FILE_FLAG_BACKUP_SEMANTICS, nullptr));
            return folder && GetFileInformationByHandle(folder.Get(), &info);
        };
        BY_HANDLE_FILE_INFORMATION first{}, second{};
        return identify(a, first) && identify(b, second) && first.dwVolumeSerialNumber == second.dwVolumeSerialNumber &&
               first.nFileIndexHigh == second.nFileIndexHigh && first.nFileIndexLow == second.nFileIndexLow;
    }

    // 前の複製先から、1つのフォルダーの分を消す。
    void ClearOldFolder()
    {
        OldFolder old = std::move(oldFolders.front()); // 途中で例外が出たら、次の起動で試し直す
        oldFolders.pop_front();
        if (!old.listed) {
            old.listed = true;
            const std::wstring root = ExtendedPath(old.path);
            const DWORD attributes = GetFileAttributesW(root.c_str()), code = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
            old.left = code != ERROR_SUCCESS && code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND;
            if (code == ERROR_SUCCESS && !SameFolder(root, options.folder)) old.names = CopyDirectories(root); // 書き方だけが違う、今の複製先は消さない
        }
        if (!old.names.empty()) {
            const std::wstring directory = JoinPath(ExtendedPath(old.path), old.names.back());
            old.names.pop_back();
            old.left |= !ClearDirectory(directory);
            oldFolders.push_front(std::move(old));
        } else if (old.left || !DriveExists(old.path)) { // 取り外したドライブは、戻ってから消す
            waitingFolders.push_back(std::move(old.path));
        } else {
            {
                const std::scoped_lock lock(mutex);
                cleared.push_back(std::move(old.path));
            }
            notify();
        }
    }
    // 記録にある複製と、記録を消す。後で試し直す必要があれば false
    bool ClearDirectory(const std::wstring& directory) const
    {
        const std::wstring file = JoinPath(directory, kIndexName);
        if (!IsPlainFolder(directory)) return true;
        std::string text;
        const ReadStatus read = ReadTextFile(file, text);
        if (read != ReadStatus::Ok) return read == ReadStatus::Missing;
        const ParsedIndex parsed = ParseIndex(text);
        if (parsed.status != StateStatus::Ok || DirectoryName(PathKey(parsed.index.path)) != std::wstring_view(directory).substr(directory.rfind(L'\\') + 1)) return true;
        bool ok = true;
        for (const CopyRecord& copy : parsed.index.copies) {
            if (Closing()) return false;
            const std::wstring image = JoinPath(directory, CopyName(copy.number));
            ok &= RemoveFile(image);
            ok &= RemoveFile(JoinPath(directory, TemporaryName(copy.number))); // 書いている途中で終わった
        }
        if (!ok || !RemoveFile(file)) return false;
        if (!RemoveDirectoryW(directory.c_str())) LogFailure("RemoveDirectoryW", GetLastError()); // ほかのファイルがあれば残る
        return true;
    }

    // 複製をやめた理由がなくなったかを確かめる。
    void Recheck()
    {
        retryAt = Clock::now() + options.retryInterval;
        if (const int code = SHCreateDirectoryExW(nullptr, options.folder.c_str(), nullptr);
            code != ERROR_SUCCESS && code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS)
            return SetStatus(Status::Unavailable);
        if (!HasSpace()) return;
        const UniqueHandle probe(CreateFileW(JoinPath(options.folder, L"write-test.tmp").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS,
                                             FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
        if (!probe) return OnWriteFailure(GetLastError());
        SetStatus(Status::Ok);
    }

    uint64_t Bytes() const
    {
        const std::scoped_lock lock(mutex);
        uint64_t bytes = 0;
        for (const auto& [key, folder] : folders) bytes += folder->bytes;
        return bytes;
    }

    // PDF の表示が待つもの。PDF のあるフォルダーは、一覧の記録を終えないと、書く場所を用意できない
    static bool IsUrgent(const Task& task)
    {
        return task.kind == Task::Kind::Reserve || task.kind == Task::Kind::Finish ||
               (task.kind == Task::Kind::Listing && std::ranges::any_of(*task.pages, [](const PageInfo& page) { return page.pdfPage != 0; }));
    }

    void Execute(Task& task)
    {
        Folder& folder = *task.folder;
        switch (task.kind) {
        case Task::Kind::Listing: return SaveListing(folder, task.pages);
        case Task::Kind::Access: return SaveAccess(folder);
        case Task::Kind::Copy: return Copy(task.folder, task.page, *task.bytes);
        case Task::Kind::Finish: return Finish(task.folder, task);
        case Task::Kind::Reserve: {
            std::optional<Writing> place = Reserve(task.folder, task.page, *task.reservation);
            const std::scoped_lock lock(mutex);
            if (task.reservation->cancelled && place) { // 用意している間に、待つのをやめた
                folder.writing.erase(task.page.name);
                folder.rewrite = true;
            }
            task.reservation->place = std::move(place);
            task.reservation->done = true;
            return;
        }
        case Task::Kind::Remove:
            folder.rewrite = true;
            if (IsPlainFolder(folder.directory)) RemoveFile(JoinPath(folder.directory, CopyName(task.number)));
            return;
        }
    }

    template <class Function>
    static void Guard(Function&& function) noexcept
    {
        try {
            function();
        } catch (const std::exception& e) { // 複製できなくても、閲覧は続ける
            LogFailure(e.what(), 0);
        }
    }

    void Run()
    {
        std::unique_lock lock(mutex);
        if (options.waitForSettings) {
            wake.wait(lock, [this] { return closing || settings; });
            if (closing) return;
        }
        lock.unlock();
        waitingFolders = options.oldFolders;
        Guard([this] { ApplyWaiting(); });
        Guard([this] { Load(); });
        BackgroundScope background; // 起動時の記録の読み込みだけは、急ぐ
        cleanupAt = Clock::now() + options.cleanupDelay;
        lock.lock();
        loaded = true;
        counting = false;
        for (const std::string& key : std::exchange(viewedEarly, {}))
            if (const auto folder = Find(key)) Push({Task::Kind::Access, folder});
        while (!closing) {
            const Clock::time_point now = Clock::now();
            const bool stopped = options.enabled && status != Status::Ok;
            if (settings) {
                busy = counting = true;
                lock.unlock();
                background.Set(false); // 新しい場所の記録を読む間だけ、急ぐ
                Guard([this] { ApplyWaiting(); });
                lock.lock();
                busy = counting = false;
                room.notify_all();
            } else if (!tasks.empty()) {
                Task task = std::move(tasks.front());
                tasks.pop_front();
                busy = true;
                const bool hurry = queuedBytes > kHurryBytes || IsUrgent(task);
                lock.unlock();
                background.Set(!hurry);
                Guard([&] { Execute(task); });
                const uint64_t bytes = task.kind == Task::Kind::Copy ? task.page.bytes : 0;
                task = {}; // ロックの外で手放す
                lock.lock();
                queuedBytes -= bytes;
                busy = false;
                room.notify_all();
            } else if (now >= cleanupAt || (stopped && now >= retryAt)) {
                const bool clean = now >= cleanupAt;
                if (clean) cleanupAt = now + options.cleanupInterval;
                busy = true;
                lock.unlock();
                background.Set(true);
                Guard([&] {
                    if (clean) Cleanup();
                    else Recheck();
                });
                lock.lock();
                busy = false;
            } else if (clearing) {
                lock.unlock();
                background.Set(true);
                bool ok = false;
                Guard([&] {
                    ClearNext();
                    ok = true;
                });
                if (!ok) EndClearing(true);
                lock.lock();
            } else if (!oldFolders.empty()) {
                lock.unlock();
                background.Set(true);
                Guard([this] { ClearOldFolder(); });
                lock.lock();
            } else {
                wake.wait_until(lock, stopped ? std::min(cleanupAt, retryAt) : cleanupAt);
            }
        }
    }
};

CopyStore::CopyStore(Options options, std::function<void()> notify) : shared_(std::make_shared<Shared>())
{
    if (!options.freeSpace) options.freeSpace = FreeSpace;
    if (!options.now) options.now = Now;
    options.folder = ExtendedPath(options.folder);
    shared_->gate = DiskSpaceGate(options.lowSpace, options.enoughSpace);
    shared_->options = std::move(options);
    shared_->notify = std::move(notify);
    std::thread([shared = shared_] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED); // 縮小に使う
        if (FAILED(com)) LogFailure("CoInitializeEx", static_cast<DWORD>(com));
        Shared::Guard([&] { shared->Run(); });
        if (SUCCEEDED(com)) CoUninitialize();
        const std::scoped_lock lock(shared->mutex);
        shared->done = true;
        shared->finished.notify_all();
    }).detach();
}

CopyStore::~CopyStore()
{
    std::deque<Shared::Task> dropped; // ロックの外で手放す
    std::unique_lock lock(shared_->mutex);
    shared_->closing = true;
    dropped.swap(shared_->tasks);
    shared_->wake.notify_all();
    shared_->room.notify_all();
    shared_->finished.wait_for(lock, std::chrono::milliseconds(800), [this] { return shared_->done; });
}

void CopyStore::Configure(Settings settings)
{
    const std::scoped_lock lock(shared_->mutex);
    shared_->settings = std::move(settings);
    shared_->wake.notify_all();
    shared_->room.notify_all();
}

void CopyStore::Clear()
{
    std::vector<std::shared_ptr<const FileBytes>> dropped; // ロックの外で手放す
    const std::scoped_lock lock(shared_->mutex);
    if (shared_->clearing) return;
    // メモリを使うことを先に済ませる。足りなければ、何も変えずに失敗する
    dropped.reserve(shared_->tasks.size());
    std::unordered_set<std::string> paused = shared_->paused;
    for (const auto& [key, folder] : shared_->folders) paused.insert(key);
    for (const auto& [key, folder] : shared_->folders)
        for (auto& [name, writing] : folder->writing) writing.cancelled = true;
    for (Shared::Task& task : shared_->tasks) {
        if (task.kind != Shared::Task::Kind::Copy) continue;
        shared_->queuedBytes -= task.page.bytes;
        dropped.push_back(std::move(task.bytes));
    }
    std::erase_if(shared_->tasks, [](const Shared::Task& task) { return task.kind == Shared::Task::Kind::Copy; });
    shared_->paused.swap(paused);
    shared_->clearing = true;
    shared_->cancelClear = shared_->clearFailed = false;
    shared_->clearLeft = 0;
    shared_->wake.notify_all();
    shared_->room.notify_all();
}

void CopyStore::CancelClear()
{
    const std::scoped_lock lock(shared_->mutex);
    shared_->cancelClear = true;
}

std::vector<std::wstring> CopyStore::TakeCleared()
{
    const std::scoped_lock lock(shared_->mutex);
    return std::exchange(shared_->cleared, {});
}

void CopyStore::SetListing(const std::string& path, PageList pages, bool external)
{
    if (!pages || (!external && std::ranges::none_of(*pages, &PageInfo::notDownloaded))) return;
    const std::string key = PathKey(path);
    const std::scoped_lock lock(shared_->mutex);
    std::shared_ptr<Shared::Folder>& folder = shared_->folders[key];
    if (!folder) {
        folder = std::make_shared<Shared::Folder>();
        folder->path = path;
        folder->directory = JoinPath(shared_->options.folder, DirectoryName(key));
        folder->accessed = shared_->options.now();
    }
    folder->eligible = true;
    folder->external = external;
    folder->pages = pages;
    shared_->Push({Shared::Task::Kind::Listing, folder, std::move(pages)});
}

void CopyStore::ReplaceListing(const std::string& path, PageList pages)
{
    const std::string key = PathKey(path);
    const std::scoped_lock lock(shared_->mutex);
    const std::shared_ptr<Shared::Folder> folder = shared_->Find(key);
    if (!folder) return;
    folder->pages = pages;
    shared_->Push({Shared::Task::Kind::Listing, folder, std::move(pages)});
}

PageList CopyStore::Listing(const std::string& path) const
{
    const std::string key = PathKey(path);
    const std::scoped_lock lock(shared_->mutex);
    const auto folder = shared_->Find(key);
    return folder ? folder->pages : nullptr;
}

std::vector<std::string> CopyStore::TakeLoaded()
{
    const std::scoped_lock lock(shared_->mutex);
    return std::exchange(shared_->loadedKeys, {});
}

void CopyStore::Touch(const std::string& path)
{
    const std::string key = PathKey(path);
    const std::scoped_lock lock(shared_->mutex);
    shared_->paused.erase(key); // 開き直したので、また複製する
    shared_->OnViewed(key);
}

void CopyStore::KeepViewing(const std::string& path)
{
    const std::string key = PathKey(path);
    const std::scoped_lock lock(shared_->mutex);
    shared_->OnViewed(key);
}

void CopyStore::SetRatings(const std::vector<std::pair<std::string, int>>& ratings)
{
    const std::scoped_lock lock(shared_->mutex);
    for (const auto& [key, rating] : ratings) {
        if (rating) shared_->ratings[key] = rating;
        else shared_->ratings.erase(key);
    }
}

CopyStore::Status CopyStore::State() const
{
    const std::scoped_lock lock(shared_->mutex);
    return shared_->options.enabled ? shared_->status : Status::Ok;
}

uint64_t CopyStore::Bytes() const { return shared_->Bytes(); }

size_t CopyStore::Count() const
{
    const std::scoped_lock lock(shared_->mutex);
    size_t count = 0;
    for (const auto& [key, folder] : shared_->folders) count += folder->copies.size();
    return count;
}

CopyStore::Storage CopyStore::Used() const
{
    const std::scoped_lock lock(shared_->mutex);
    Storage used{0, 0, !shared_->counting && !shared_->settings, shared_->clearing, shared_->clearLeft, shared_->clearFailed};
    for (const auto& [key, folder] : shared_->folders) {
        used.bytes += folder->bytes;
        used.count += folder->copies.size();
    }
    return used;
}

bool CopyStore::HasCopies(const std::string& path) const
{
    const std::string key = PathKey(path);
    const std::scoped_lock lock(shared_->mutex);
    const auto folder = shared_->Find(key);
    return folder && !folder->copies.empty();
}

bool CopyStore::Idle() const
{
    const std::scoped_lock lock(shared_->mutex);
    return shared_->loaded && !shared_->busy && !shared_->clearing && !shared_->settings && shared_->tasks.empty();
}

Preloader::Functions CopyStore::Connect(Preloader::Functions functions) const
{
    functions.copies = [shared = shared_](const std::wstring& path) -> Preloader::FindCopyFunction {
        const std::string key = PathKey(ToUtf8(path));
        const std::scoped_lock lock(shared->mutex);
        const auto folder = shared->Find(key);
        if (!folder) return {};
        return [shared, folder](const PageInfo& page) { return shared->HasCopy(*folder, page); };
    };
    functions.readCopy = [shared = shared_](const std::wstring& path, const PageInfo& page, const std::stop_token& stop) {
        std::wstring file;
        const auto record = shared->FindRecord(PathKey(ToUtf8(path)), page.name, file);
        if (!record || !Matches(*record, page)) throw LoadFailure(LoadError::NotFound, "copy: no record");
        Preloader::Copy copy{ReadImageFile(file, stop), record->original};
        if (copy.bytes.size() != record->stored) throw LoadFailure(LoadError::ReadFailed, "copy: size");
        return copy;
    };
    functions.openCopy = [shared = shared_](const std::wstring& path, const PageInfo& page) { return shared->OpenCopy(PathKey(ToUtf8(path)), page); };
    functions.copyPdf = [shared = shared_](const std::wstring& path, const PageInfo& page, const std::stop_token& stop, std::atomic<uint64_t>& progress) {
        return shared->CopyPdf(path, page, stop, progress);
    };
    functions.badCopy = [shared = shared_](const std::wstring& path, const PageInfo& page) { shared->OnBadCopy(PathKey(ToUtf8(path)), page.name); };
    functions.loaded = [shared = shared_](const std::wstring& path, const PageInfo& page, std::shared_ptr<const FileBytes> bytes) {
        shared->OnLoaded(PathKey(ToUtf8(path)), page, std::move(bytes));
    };
    return functions;
}

PageLoader::LoadPdfFunction CopyStore::Connect(PageLoader::LoadPdfFunction load) const
{
    return [shared = shared_, load = std::move(load)](const std::wstring& path, bool direct, const std::stop_token& stop) {
        const size_t slash = path.rfind(L'\\');
        std::wstring file;
        const auto record = direct || slash == std::wstring::npos ? std::nullopt : shared->FindRecord(PathKey(ToUtf8(path.substr(0, slash))), ToUtf8(path.substr(slash + 1)), file);
        if (record) {
            try {
                return OpenPdfFile(file);
            } catch (const LoadFailure&) { // 複製を使えなければ、保存場所から読む
            }
        }
        return load(path, direct, stop);
    };
}

PageLoader::ReadFolderFunction CopyStore::FolderReader() const
{
    return [shared = shared_](const std::wstring& path, const std::stop_token& stop) {
        PageList known;
        {
            const std::string key = PathKey(ToUtf8(path));
            const std::scoped_lock lock(shared->mutex);
            if (const auto folder = shared->Find(key)) known = folder->pages;
        }
        return ReadFolderAgain(path, known ? std::span<const PageInfo>(*known) : std::span<const PageInfo>(), stop);
    };
}

PageLoader::LoadImageFunction CopyStore::Connect(PageLoader::LoadImageFunction load) const{
    return [shared = shared_, load = std::move(load)](const std::wstring& path, Size area, const std::stop_token& stop) {
        const size_t slash = path.rfind(L'\\');
        std::wstring file;
        const auto record = slash == std::wstring::npos ? std::nullopt : shared->FindRecord(PathKey(ToUtf8(path.substr(0, slash))), ToUtf8(path.substr(slash + 1)), file);
        if (record && !record->original.width) {
            try {
                return LoadImageFile(file, area, stop);
            } catch (const LoadFailure&) { // 複製を使えなければ、保存場所から読む
            }
        }
        return load(path, area, stop);
    };
}

} // namespace iv
