#include "platform/log.h"

#include "core/log_text.h"
#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/handles.h"
#include "platform/location.h"

#include <windows.h>
#include <shlobj_core.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace iv {

struct Log::Shared {
    struct Entry {
        SYSTEMTIME time{};
        DWORD thread = 0;
        std::string text;
        uint64_t count = 1; // 続けて届いた、同じ内容の数
    };
    using Clock = std::chrono::steady_clock;

    Options options;

    std::mutex mutex;
    std::condition_variable wake, finished;
    std::deque<Entry> queue;
    size_t queuedBytes = 0;
    uint64_t dropped = 0;
    bool closing = false, done = false;
    bool failed = false; // 書けなかった。以後は受け取らない

    // ここから下は、書き込みのスレッドだけが使う
    Limits limits;
    UniqueHandle file;
    uint64_t written = 0;
    std::string last;     // 最後に書いた内容
    uint64_t repeats = 0; // その後に続いた、まだ書いていない同じ内容の数
    Entry repeated;       // その最後のもの
    Clock::time_point repeatsAt;

    void Add(std::string_view text)
    {
        const std::scoped_lock lock(mutex);
        if (failed || closing) return;
        if (!queue.empty() && queue.back().text == text) {
            ++queue.back().count;
            GetLocalTime(&queue.back().time);
            return;
        }
        if (queuedBytes + text.size() > options.maxQueuedBytes) {
            ++dropped;
            return;
        }
        Entry entry{{}, GetCurrentThreadId(), std::string(text)};
        GetLocalTime(&entry.time);
        queue.push_back(std::move(entry));
        queuedBytes += text.size();
        wake.notify_all();
    }

    static LogTime Convert(const SYSTEMTIME& time)
    {
        return {time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds};
    }

    // 書けなければ false
    bool Append(std::string_view text)
    {
        DWORD bytes = 0;
        if (!WriteFile(file.Get(), text.data(), static_cast<DWORD>(text.size()), &bytes, nullptr) || bytes != text.size()) return false;
        written += bytes;
        return true;
    }

    bool OpenNext(const Entry& entry)
    {
        const LogTime time = Convert(entry.time);
        const int code = SHCreateDirectoryExW(nullptr, options.folder.c_str(), nullptr);
        if (code != ERROR_SUCCESS && code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) return false;
        std::vector<std::string> names = List();
        std::string name;
        file = {};
        for (int part = NextLogPart(names, time); !file && part <= kLastLogPart; ++part) {
            name = LogFileName(time, part);
            file = UniqueHandle(CreateFileW(JoinPath(options.folder, ToWide(name)).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                                            FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!file && GetLastError() != ERROR_FILE_EXISTS) return false;
        }
        if (!file) return false;
        written = 0;
        for (const std::string& old : OldLogs(std::move(names), name, limits.files)) DeleteFileW(JoinPath(options.folder, ToWide(old)).c_str()); // 使用中なら、次の機会に消す
        return options.header.empty() || Append(LogLine(time, entry.thread, options.header));
    }

    std::vector<std::string> List() const
    {
        std::vector<std::string> names;
        WIN32_FIND_DATAW data;
        const UniqueFind find(FindFirstFileExW(JoinPath(options.folder, L"ImageViewer-*.log").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0));
        if (!find) return names;
        do {
            if (!(data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) names.push_back(ToUtf8(data.cFileName));
        } while (FindNextFileW(find.Get(), &data));
        return names;
    }

    bool WriteLine(const Entry& entry, std::string_view text)
    {
        const std::string line = LogLine(Convert(entry.time), entry.thread, text);
        if ((!file || written + line.size() > limits.bytes) && !OpenNext(entry)) return false;
        return Append(line);
    }
    bool WriteRepeats()
    {
        if (repeats == 0) return true;
        return WriteLine(repeated, "(repeated " + std::to_string(std::exchange(repeats, 0)) + " more times)");
    }
    bool Write(Entry& entry)
    {
        uint64_t more = entry.count;
        if (entry.text != last) {
            if (!WriteRepeats() || !WriteLine(entry, entry.text)) return false;
            last = entry.text;
            --more;
        }
        if (more == 0) return true;
        if (repeats == 0) repeatsAt = Clock::now() + options.repeatInterval;
        repeats += more;
        repeated = std::move(entry);
        return true;
    }

    // 続けられなければ false
    bool WriteAll(std::deque<Entry>& entries, uint64_t lost, bool end)
    {
        for (Entry& entry : entries)
            if (!Write(entry)) return false;
        if (lost > 0) {
            Entry entry{{}, GetCurrentThreadId(), std::to_string(lost) + " entries were dropped"};
            GetLocalTime(&entry.time);
            if (!Write(entry)) return false;
        }
        return (!end && Clock::now() < repeatsAt) || WriteRepeats();
    }

    void Run()
    {
        if (options.limits) limits = options.limits();
        std::unique_lock lock(mutex);
        while (true) {
            const auto ready = [this] { return closing || !queue.empty(); };
            if (repeats > 0) wake.wait_until(lock, repeatsAt, ready);
            else wake.wait(lock, ready);
            const bool end = closing;
            std::deque<Entry> entries = std::exchange(queue, {});
            const uint64_t lost = std::exchange(dropped, 0);
            queuedBytes = 0;
            lock.unlock();
            const bool ok = WriteAll(entries, lost, end);
            lock.lock();
            if (ok && !end) continue;
            failed = true;
            queue.clear();
            return;
        }
    }
};

namespace {

// 終了の途中でも、切り離したスレッドが呼ぶことがある。破棄しない
struct Current {
    std::mutex mutex;
    std::shared_ptr<void> log;
};
Current& CurrentLog()
{
    static Current* const current = new Current;
    return *current;
}

} // namespace

Log::Log(Options options) : shared_(std::make_shared<Shared>())
{
    shared_->options = std::move(options);
    std::thread([shared = shared_] {
        try {
            shared->Run();
        } catch (const std::exception&) { // ログは諦める
        }
        const std::scoped_lock lock(shared->mutex);
        shared->failed = shared->done = true;
        shared->queue.clear();
        shared->finished.notify_all();
    }).detach();
    Current& current = CurrentLog();
    const std::scoped_lock lock(current.mutex);
    current.log = shared_;
}

Log::~Log()
{
    {
        Current& current = CurrentLog();
        const std::scoped_lock lock(current.mutex);
        if (current.log == shared_) current.log.reset();
    }
    std::unique_lock lock(shared_->mutex);
    shared_->closing = true;
    shared_->wake.notify_all();
    shared_->finished.wait_for(lock, std::chrono::milliseconds(500), [this] { return shared_->done; });
}

void LogEvent(std::string_view text) noexcept
{
    try {
        std::shared_ptr<Log::Shared> log;
        {
            Current& current = CurrentLog();
            const std::scoped_lock lock(current.mutex);
            log = std::static_pointer_cast<Log::Shared>(current.log);
        }
        if (log) log->Add(text);
    } catch (const std::exception&) { // 記録できなくても、呼び出し元の処理は続ける
    }
}

std::string DescribeSystem()
{
    OSVERSIONINFOW version{sizeof version};
    using GetVersionFunction = LONG(WINAPI*)(OSVERSIONINFOW*);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto getVersion = ntdll ? reinterpret_cast<GetVersionFunction>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion"))) : nullptr; // GetVersionEx は、互換性のための値を返す
    if (getVersion) getVersion(&version);
    return "Windows " + std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion) + "." + std::to_string(version.dwBuildNumber) + ", " +
           std::to_string(GetMemoryStatus().installed >> 20) + " MB, " + std::to_string(std::thread::hardware_concurrency()) + " processors";
}

} // namespace iv
