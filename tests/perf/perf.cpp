// 応答、メモリ、大量データの計測。scripts/perf.ps1 と scripts/stress.ps1 から使う。
#include "platform/handles.h"
#include "platform/natural_order.h"
#include "core/copy_index.h"
#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "sample_image.h"
#include "sample_pdf.h"
#include "temp_folder.h"
#include "ui/main_window.h"
#include "ui/resource.h"

#include <windows.h>

#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

using namespace iv;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock; // QueryPerformanceCounter を使っている

namespace {

int missed = 0;

void LowMemory(const fs::path& folder, size_t limitMb);

double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

double Percentile(std::vector<double> values, double percent)
{
    if (values.empty()) return 0;
    std::ranges::sort(values);
    const auto rank = static_cast<size_t>(std::ceil(percent / 100 * static_cast<double>(values.size())));
    return values[std::max<size_t>(rank, 1) - 1];
}

void Judge(const char* name, double value, double limit, const char* unit)
{
    const bool ok = value <= limit;
    missed += !ok;
    printf("%s %s: %.1f %s (target <= %.0f)\n", ok ? "OK  " : "OVER", name, value, unit, limit);
}

void Expect(const char* name, bool ok)
{
    missed += !ok;
    printf("%s %s\n", ok ? "OK  " : "FAIL", name);
}

void JudgeTimes(const char* name, const std::vector<double>& values, double limit)
{
    printf("     %s: n=%zu median %.1f p95 %.1f max %.1f ms\n", name, values.size(), Percentile(values, 50),
           Percentile(values, 95), Percentile(values, 100));
    Judge(name, Percentile(values, 95), limit, "ms p95");
}

PROCESS_MEMORY_COUNTERS_EX Memory(HANDLE process = GetCurrentProcess())
{
    PROCESS_MEMORY_COUNTERS_EX counters{sizeof counters};
    GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters);
    return counters;
}

double PrivateMb(HANDLE process = GetCurrentProcess()) { return static_cast<double>(Memory(process).PrivateUsage) / (1 << 20); }

// 画面を動かしながら、描画の時刻を記録する。
class Session {
public:
    explicit Session(const MainWindow::Options& options = {}, Size area = {}) : window_(options)
    {
        window_.View().SetPaintObserver([this](bool image) {
            const auto now = Clock::now();
            if (!painted_) painted_ = now;
            if (image && !image_) image_ = now;
            if (observer) observer(image, now);
        });
        if (area.width) {
            // SWP_NOSENDCHANGING を付け、モニターより大きくする(1920x1080 の画面で 4K の量を測るため)。
            const Size view = window_.View().Area();
            RECT frame{};
            GetWindowRect(window_.Handle(), &frame);
            SetWindowPos(window_.Handle(), nullptr, 0, 0, frame.right - frame.left + static_cast<int>(area.width - view.width),
                         frame.bottom - frame.top + static_cast<int>(area.height - view.height), SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
            if (window_.View().Area() != area) throw std::runtime_error("cannot set the view size");
        }
        ShowWindow(window_.Handle(), SW_SHOWNOACTIVATE);
        Until([this] { return painted_ || window_.Folders().Count() > 0; }); // 前回の一覧があると、画像の画面は描かれない
    }

    MainWindow& Window() { return window_; }
    void Reset() { painted_.reset(); image_.reset(); }
    std::optional<Clock::time_point> Painted() const { return painted_; }
    std::optional<Clock::time_point> ImageShown() const { return image_; }

    template <class Condition>
    bool Until(Condition condition, std::chrono::seconds timeout = std::chrono::seconds(60))
    {
        const auto deadline = Clock::now() + timeout;
        while (!condition()) {
            if (Clock::now() > deadline) return false;
            Sample();
            MSG message;
            if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
                continue;
            }
            if (IgnoreUser(message) || window_.PreTranslate(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return true;
    }

    // 登録済みのフォルダーは読み直さないので、開く時間を計る前に一覧から外す
    void Clear()
    {
        while (window_.Folders().Count() > 0) window_.RemoveFolder(0);
    }
    bool Open(const fs::path& folder)
    {
        Clear();
        Reset();
        window_.OpenFolder(folder.wstring());
        return Until([this] { return image_ || window_.State().CurrentScreen() == Screen::Error; });
    }
    void Key(WPARAM key) { PostMessageW(window_.View().Handle(), WM_KEYDOWN, key, 1); }
    bool Settle()
    {
        return Until([this] { return window_.State().CurrentScreen() != Screen::Loading; });
    }

    // 先読みを除くメモリのピーク
    double OtherPeakMb() const { return otherPeak_; }
    std::function<void(bool image, Clock::time_point now)> observer;

private:
    // 計測中にこの PC のキーボードが使われても、結果を変えない。計測の入力は PostMessageW で送るので、スキャンコードがない。
    // Ctrl が押されていると、計測の ↓ が Ctrl+↓ として無視される。
    static bool IgnoreUser(const MSG& message)
    {
        if (message.message < WM_KEYFIRST || message.message > WM_KEYLAST) return false;
        if ((message.lParam & 0xFF0000) != 0) return true;
        BYTE keys[256]{};
        SetKeyboardState(keys); // このスレッドの状態だけが変わる
        return false;
    }

    void Sample()
    {
        const auto now = Clock::now();
        if (now - sampled_ < std::chrono::milliseconds(5)) return;
        sampled_ = now;
        const uint64_t preload = window_.Preload().UsedBytes(), all = Memory().PrivateUsage;
        otherPeak_ = std::max(otherPeak_, static_cast<double>(all > preload ? all - preload : 0) / (1 << 20));
    }

    Clock::time_point sampled_{};
    double otherPeak_ = 0;
    MainWindow window_;
    std::optional<Clock::time_point> painted_, image_;
};

// 別のスレッドから、UI スレッドが応答するまでの時間を測り続ける。
class StallWatch {
public:
    explicit StallWatch(HWND window)
        : thread_([this, window](const std::stop_token& stop) {
              while (!stop.stop_requested()) {
                  const auto begin = Clock::now();
                  SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_NORMAL, 1000, nullptr); // 呼び出し側が終了を待つ間も戻れるようにする
                  if (!stop.stop_requested()) longest_ = std::max(longest_.load(), Ms(Clock::now() - begin));
                  std::this_thread::sleep_for(std::chrono::milliseconds(1));
              }
          }) {}
    double Longest() const { return longest_; }

private:
    std::atomic<double> longest_ = 0;
    std::jthread thread_;
};

std::vector<std::wstring> Subfolders(const fs::path& parent, size_t count)
{
    std::vector<std::wstring> folders;
    for (const auto& entry : fs::directory_iterator(parent))
        if (entry.is_directory()) folders.push_back(entry.path().wstring());
    std::ranges::sort(folders, [](const auto& a, const auto& b) { return CompareNatural(ToUtf8(a), ToUtf8(b)) < 0; });
    folders.resize(std::min(folders.size(), count));
    return folders;
}

// CopyStore と同じ形で、folders x pages 件の複製を作る。元のフォルダーは \\nas\番号
void MakeCopies(const fs::path& root, int folders, int pages, uint64_t accessed)
{
    std::vector<std::jthread> threads;
    constexpr int kThreads = 8;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([=] {
            const std::string image(1000, 'x');
            for (int f = t; f < folders; f += kThreads) {
                CopyIndex index{"\\\\nas\\" + std::to_string(f), accessed, {}, {}};
                uint64_t hash = 14695981039346656037ull;
                for (const char c : PathKey(index.path)) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ull;
                char name[17];
                snprintf(name, sizeof name, "%016llx", hash);
                const fs::path folder = root / name;
                fs::create_directories(folder);
                for (int p = 1; p <= pages; ++p) {
                    const std::string file = std::to_string(p);
                    index.pages.push_back({file + ".jpg", image.size(), false, 1});
                    index.copies.push_back({static_cast<uint64_t>(p), file + ".jpg", image.size(), 1, image.size(), {}});
                    std::ofstream(folder / (file + ".img"), std::ios::binary) << image;
                }
                std::ofstream(folder / L"index.txt", std::ios::binary) << FormatIndex(index);
            }
        });
}

// 一覧、並び順、記録を、アプリと同じ形で書く。記録は count 件で、folders の分は、日時がすべて違う
void WriteState(const test::TempFolder& data, const std::vector<std::wstring>& folders, size_t count, FolderOrder order)
{
    SavedState state;
    std::vector<FolderRecord> records;
    for (const std::wstring& folder : folders) {
        state.folders.push_back({ToUtf8(folder), {}});
        if (records.size() < count) records.push_back({ToUtf8(folder), 1'700'000'000 + records.size() * 7919 % 10007, "1.jpg"});
    }
    while (records.size() < count) records.push_back({"\\\\nas\\removed\\" + std::to_string(records.size()), 1'600'000'000 + records.size(), "1.jpg"});
    Settings settings;
    settings.order = order;
    const auto write = [&data](const wchar_t* name, const std::string& text) { data.Write(name, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}); };
    write(L"folders.txt", FormatState(state));
    write(L"settings.txt", FormatSettings(settings));
    if (count) write(L"records.txt", FormatRecords(records));
}

uint64_t UnixTime() { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()); }

// 登録済みのフォルダーを渡すと、一覧が表示されるまでを測る。copies なら5万件の複製の記録、records なら1万件のフォルダーの記録がある状態にする。
void Startup(const std::wstring& exe, const std::vector<std::wstring>& folders = {}, bool copies = false, bool records = false)
{
    const test::TempFolder data; // 利用者のデータに触れない
    if (copies) MakeCopies(data.Path() / L"copies", 100, 500, UnixTime());
    if (!folders.empty()) {
        WriteState(data, folders, records ? 10000 : 0, records ? FolderOrder::Newest : FolderOrder::Manual);
        printf("     %zu folders registered\n", folders.size());
    }
    std::vector<double> times, memory;
    for (int i = 0; i < 33; ++i) {
        STARTUPINFOW startup{sizeof startup};
        PROCESS_INFORMATION info{};
        std::wstring command = L"\"" + exe + L"\" --data-folder \"" + data.Path().wstring() + L"\"";
        const auto begin = Clock::now();
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info))
            throw std::runtime_error("CreateProcessW");
        const UniqueHandle process(info.hProcess), thread(info.hThread);
        WaitForInputIdle(process.Get(), 10000);
        HWND window = nullptr;
        while (Ms(Clock::now() - begin) < 10000) {
            DWORD id = 0;
            while ((window = FindWindowExW(nullptr, window, L"ImageViewerMain", nullptr)) != nullptr) {
                GetWindowThreadProcessId(window, &id);
                if (id == info.dwProcessId) break;
            }
            if (window && IsWindowVisible(window)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        // 最初の描画が始まるまで待ち、終わって操作を受け付けるまでを測る。
        const HWND tiles = FindWindowExW(window, nullptr, L"ImageViewerTiles", nullptr);
        const HWND view = folders.empty() ? FindWindowExW(window, nullptr, L"ImageViewerView", nullptr)
                                          : FindWindowExW(tiles, nullptr, L"SysListView32", nullptr);
        while (!IsWindowVisible(view) && Ms(Clock::now() - begin) < 10000) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        while (GetUpdateRect(view, nullptr, FALSE) && Ms(Clock::now() - begin) < 10000)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        SendMessageW(window, WM_NULL, 0, 0);
        const double elapsed = Ms(Clock::now() - begin);
        if (i >= 3) { // 最初の3回はウォームアップ
            times.push_back(elapsed);
            memory.push_back(PrivateMb(process.Get()));
        }
        PostMessageW(window, WM_CLOSE, 0, 0);
        if (WaitForSingleObject(process.Get(), 5000) != WAIT_OBJECT_0) {
            TerminateProcess(process.Get(), 1); // 自分が起動したものだけを止める
            Expect("application closes", false);
        }
    }
    JudgeTimes("startup", times, 1000);
    if (folders.empty()) {
        Judge("private bytes after startup", Percentile(memory, 100), 50, "MB");
        return;
    }
    // すぐに先読みが始まり、外からは見分けられない。このプロセスの中で動かし、先読みが落ち着いてから、その分を除く
    printf("     private bytes including preloading: median %.1f max %.1f MB\n", Percentile(memory, 50), Percentile(memory, 100));
    MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.memoryLimit = 256ull << 20;
    if (copies) options.copies.folder = (data.Path() / L"copies").wstring();
    Session session(options);
    MainWindow& window = session.Window();
    Expect("folders are restored", session.Until([&] {
        if (window.Folders().Count() != folders.size() || !window.Settled() || (copies && !window.Copies()->Idle())) return false;
        const ListPosition visible = window.Tiles().Visible(); // 並べ替えていると、選択したフォルダーは先頭とは限らない
        for (size_t i = visible.first; i < visible.first + visible.count; ++i)
            if (!window.FindThumbnail(i)) return false;
        return visible.count > 0;
    }));
    if (copies) printf("     %zu copies on record\n", window.Copies()->Count());
    if (records) Expect("10,000 records are read", window.Records().Count() == 10000);
    if (records) Expect("the last selected folder is shown", window.CurrentSettings().order == FolderOrder::Newest && window.Folders().At(window.Tiles().Selected()).manual == 0);
    Judge("private bytes after startup without preloading", PrivateMb() - static_cast<double>(window.Preload().UsedBytes()) / (1 << 20), 50, "MB");
}

void Flip(const fs::path& folder)
{
    Session session;
    Expect("folder opens", session.Open(folder));
    session.Until([&] { return session.Window().Preload().Idle(); });
    printf("     preloaded: %.0f MB of %.0f MB limit\n", static_cast<double>(session.Window().Preload().UsedBytes()) / (1 << 20),
           static_cast<double>(session.Window().MemoryLimit()) / (1 << 20));
    std::vector<double> first, image;
    const StallWatch stall(session.Window().Handle());
    for (int i = 0; i < 210; ++i) {
        session.Reset();
        const auto begin = Clock::now();
        session.Key(VK_RIGHT);
        if (!session.Until([&] { return session.ImageShown().has_value(); }, std::chrono::seconds(10))) {
            Expect("image is shown", false);
            break;
        }
        if (i < 10) continue;
        first.push_back(Ms(*session.Painted() - begin));
        image.push_back(Ms(*session.ImageShown() - begin));
    }
    JudgeTimes("key to first paint", first, 100);
    JudgeTimes("key to image", image, 100);

    std::vector<double> full;
    for (int i = 0; i < 30; ++i) {
        session.Reset();
        const auto begin = Clock::now();
        session.Key(VK_F11);
        session.Until([&] { return session.Painted().has_value(); });
        full.push_back(Ms(*session.Painted() - begin));
        session.Settle();
    }
    JudgeTimes("fullscreen toggle", full, 100);

    std::vector<double> open;
    for (int i = 0; i < 30; ++i) {
        session.Reset();
        session.Clear();
        session.Until([&] { return session.Painted().has_value(); }); // 一覧から外した後の描画は、開く時間に含めない
        const auto begin = Clock::now();
        session.Open(folder);
        open.push_back(Ms(Clock::now() - begin));
    }
    JudgeTimes("open 500-image folder to first image", open, 300);
    Judge("longest UI stall", stall.Longest(), 50, "ms");
    Judge("peak memory without preloading", session.OtherPeakMb(), 300, "MB");
    Judge("peak preload over limit", static_cast<double>(session.Window().Preload().PeakBytes()) - static_cast<double>(session.Window().MemoryLimit()), 0, "bytes");
}

// \\nas\x を folder に読み替える。複製しながらのめくりと、応答しない保存場所の開き直し。
void Copies(const fs::path& folder)
{
    const test::TempFolder data;
    const auto delay = std::make_shared<std::atomic<int>>(0); // 一覧と画像の応答にかかる時間(ms)
    const auto real = [folder](const std::wstring& path) { return folder.wstring() + path.substr(std::size(L"\\\\nas\\x") - 1); };
    const auto wait = [delay](const std::stop_token& stop) {
        for (int i = 0; i < *delay && !stop.stop_requested(); i += 10) Sleep(10);
    };
    MainWindow::Options options;
    options.copies.folder = (data.Path() / L"copies").wstring();
    options.readFolder = [=](const std::wstring& path, const std::stop_token& stop) { wait(stop); return ReadFolder(real(path), stop); };
    options.pageFunctions.read = [=](const std::wstring& path, const std::stop_token& stop) { wait(stop); return ReadImageFile(real(path), stop); };
    size_t copied = 0;
    {
        Session session(options);
        const CopyStore& store = *session.Window().Copies();
        Expect("folder opens", session.Open(L"\\\\nas\\x"));
        Expect("copying starts", session.Until([&] { return store.Count() > 0 && session.Window().FindImage(10); }));
        int loading = 0;
        session.observer = [&](bool image, Clock::time_point) { loading += !image; };
        const StallWatch stall(session.Window().Handle());
        const size_t before = store.Count();
        std::vector<double> times;
        for (int i = 0; i < 200; ++i) {
            session.Reset();
            const auto begin = Clock::now();
            session.Key(VK_RIGHT);
            if (!session.Until([&] { return session.ImageShown().has_value(); }, std::chrono::seconds(10))) break;
            times.push_back(Ms(*session.ImageShown() - begin));
            session.Until([&] { return Ms(Clock::now() - begin) >= 33; }); // 押し続けたときの速さ
        }
        printf("     copies: %zu to %zu while flipping\n", before, store.Count());
        Expect("copies are written while flipping", store.Count() > before && times.size() == 200);
        JudgeTimes("key to image while copying", times, 100);
        Judge("'loading' shown while copying", loading, 0, "times");
        Judge("longest UI stall", stall.Longest(), 50, "ms");
        session.observer = nullptr;
        Expect("copying ends", session.Until([&] { return session.Window().Preload().Idle() && store.Idle(); }, std::chrono::seconds(120)));
        copied = store.Count();
        printf("     %zu copies, %.0f MB\n", copied, static_cast<double>(store.Bytes()) / (1 << 20));
    }
    *delay = 5000; // 休止中の NAS を起こす間
    Session session(options);
    Expect("records are read", session.Until([&] { return session.Window().Copies()->Idle() && session.Window().Copies()->Count() == copied; }));
    std::vector<double> open;
    for (int i = 0; i < 33; ++i) {
        session.Reset();
        session.Clear();
        session.Until([&] { return session.Painted().has_value(); }, std::chrono::seconds(1));
        const auto begin = Clock::now();
        session.Open(L"\\\\nas\\x");
        if (i >= 3) open.push_back(Ms(Clock::now() - begin));
        if (session.Window().State().CurrentScreen() != Screen::Page) Expect("page is shown", false);
    }
    JudgeTimes("reopen from copies, unresponsive location", open, 100);
}

// 期限の過ぎた複製を消す間の UI スレッドと、途中での終了。
void Cleanup(int count)
{
    const test::TempFolder data;
    const fs::path root = data.Path() / L"copies";
    MakeCopies(root, count / 500, 500, UnixTime() - 86400 * 30);
    MainWindow::Options options;
    options.copies.folder = root.wstring();
    options.copies.cleanupDelay = std::chrono::milliseconds(0);
    for (const bool cancel : {true, false}) {
        auto session = std::make_unique<Session>(options);
        const CopyStore& store = *session->Window().Copies();
        const auto begin = Clock::now();
        size_t most = 0;
        bool reached = false;
        {
            const StallWatch stall(session->Window().Handle());
            reached = session->Until([&] {
                const size_t now = store.Count();
                most = std::max(most, now);
                return most > 0 && (cancel ? now + 1000 < most : now == 0 && store.Idle());
            }, std::chrono::seconds(300));
            Judge("longest UI stall", stall.Longest(), 50, "ms");
        }
        Expect(cancel ? "cleanup starts" : "cleanup ends", reached);
        printf("     %zu copies found, %.1f s\n", most, Ms(Clock::now() - begin) / 1000);
        const auto closing = Clock::now();
        session.reset();
        Judge(cancel ? "close during cleanup" : "close", Ms(Clock::now() - closing), 1000, "ms");
        if (cancel) Expect("cleanup stops halfway", !fs::is_empty(root));
    }
    Expect("nothing is left", !fs::exists(root) || fs::is_empty(root));
}

// 複製をすべて消す間のめくり、中止、途中での終了。
void ClearCopies(int count, const fs::path& images)
{
    const test::TempFolder data;
    const fs::path root = data.Path() / L"copies";
    MakeCopies(root, count / 500, 500, UnixTime());
    MainWindow::Options options;
    options.copies.folder = root.wstring();
    SettingsContext context; // 設定画面に渡されるものを、直接使う
    options.editSettings = [&](HWND, const SettingsContext& given) { return context = given, std::optional<Settings>(); };
    const auto remaining = [&] {
        size_t files = 0;
        for (const auto& entry : fs::recursive_directory_iterator(root)) files += entry.path().extension() == L".img";
        return files;
    };
    size_t rest = 0;
    {
        auto session = std::make_unique<Session>(options);
        MainWindow& window = session->Window();
        const CopyStore& store = *window.Copies();
        Expect("copies are found", session->Until([&] { return store.Used().counted && store.Count() == static_cast<size_t>(count); }));
        Expect("folder opens", session->Open(images) && session->Until([&] { return window.Preload().Idle(); }));
        window.OpenSettings();

        std::vector<double> stops;
        std::vector<double> times;
        {
            const StallWatch stall(window.Handle());
            for (int i = 0; i < 5; ++i) {
                const size_t before = store.Count();
                context.clearCopies();
                session->Until([&] { return store.Count() + 200 < before; });
                const auto begin = Clock::now();
                context.cancelClearing();
                session->Until([&] { return !store.Used().clearing; });
                stops.push_back(Ms(Clock::now() - begin));
            }
            const size_t before = store.Count();
            context.clearCopies();
            while (times.size() < 60 && store.Used().clearing) {
                session->Reset();
                const auto begin = Clock::now();
                session->Key(VK_RIGHT);
                if (!session->Until([&] { return session->ImageShown().has_value(); }, std::chrono::seconds(10))) break;
                times.push_back(Ms(*session->ImageShown() - begin));
                session->Until([&] { return Ms(Clock::now() - begin) >= 33; });
            }
            printf("     copies: %zu to %zu while flipping\n", before, store.Count());
            Judge("longest UI stall", stall.Longest(), 50, "ms");
        }
        Judge("cancel clearing (max of 5)", Percentile(stops, 100), 1000, "ms");
        Expect("flipping while clearing", times.size() >= 30);
        JudgeTimes("key to image while clearing", times, 100);
        if (!store.Used().clearing) context.clearCopies();
        const auto closing = Clock::now();
        session.reset();
        Judge("close during clearing", Ms(Clock::now() - closing), 1000, "ms");
        rest = remaining();
    }
    Session session(options);
    const CopyStore& store = *session.Window().Copies();
    Expect("the rest is usable after restart", session.Until([&] { return store.Used().counted; }) && store.Count() == rest);
    session.Window().OpenSettings();
    const auto begin = Clock::now();
    context.clearCopies();
    Expect("clearing ends", session.Until([&] { return !store.Used().clearing; }, std::chrono::seconds(300)));
    const double seconds = Ms(Clock::now() - begin) / 1000;
    printf("     %zu copies cleared in %.1f s (%.0f per second)\n", rest, seconds, static_cast<double>(rest) / seconds);
    Expect("nothing is left", store.Used().count == 0 && store.Used().left == 0 && remaining() == 0);
}

// 設定画面を開くまでと、OK を押してから操作できるようになるまで。copies なら、5万件の複製がある状態にする
void SettingsScreen(const std::wstring& exe, bool copies)
{
    const test::TempFolder data;
    if (copies) MakeCopies(data.Path() / L"copies", 100, 500, UnixTime());
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION info{};
    std::wstring command = L"\"" + exe + L"\" --data-folder \"" + data.Path().wstring() + L"\"";
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info)) throw std::runtime_error("CreateProcessW");
    const UniqueHandle process(info.hProcess), thread(info.hThread);
    const auto find = [&](const wchar_t* type) {
        HWND window = nullptr;
        while ((window = FindWindowExW(nullptr, window, type, nullptr)) != nullptr) {
            DWORD id = 0;
            GetWindowThreadProcessId(window, &id);
            if (id == info.dwProcessId && IsWindowVisible(window)) break;
        }
        return window;
    };
    const auto wait = [](const auto& condition) {
        const auto begin = Clock::now();
        while (!condition()) {
            if (Ms(Clock::now() - begin) > 5000) return false;
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        return true;
    };
    WaitForInputIdle(process.Get(), 10000);
    HWND window = nullptr, dialog = nullptr;
    bool ok = wait([&] { return (window = find(L"ImageViewerMain")) != nullptr; });
    std::this_thread::sleep_for(std::chrono::milliseconds(500)); // 起動の処理を含めない
    std::vector<double> open, apply;
    for (int i = 0; ok && i < 33; ++i) {
        auto begin = Clock::now();
        PostMessageW(window, WM_COMMAND, IDC_SETTINGS, 0);
        ok = wait([&] { return (dialog = find(L"#32770")) != nullptr; }) && wait([&] { return !GetUpdateRect(dialog, nullptr, FALSE); });
        SendMessageW(dialog, WM_NULL, 0, 0);
        if (i >= 3) open.push_back(Ms(Clock::now() - begin));
        SendMessageW(GetDlgItem(dialog, IDC_MEMORY), WM_SETTEXT, 0, reinterpret_cast<LPARAM>(i % 2 ? L"600" : L"700"));
        begin = Clock::now();
        PostMessageW(dialog, WM_COMMAND, IDOK, 0);
        ok = ok && wait([&] { return !IsWindow(dialog) && IsWindowEnabled(window); });
        SendMessageW(window, WM_NULL, 0, 0);
        if (i >= 3) apply.push_back(Ms(Clock::now() - begin));
    }
    Expect("settings screen opens and closes", ok);
    if (ok) {
        JudgeTimes("open settings", open, 100);
        JudgeTimes("apply settings", apply, 100);
    }
    PostMessageW(window, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(process.Get(), 5000) != WAIT_OBJECT_0) {
        TerminateProcess(process.Get(), 1); // 自分が起動したものだけを止める
        Expect("application closes", false);
    }
}

// 保存先を変えて、前の場所の複製を消す間の UI スレッドと、途中での終了。
void MoveCopies(int count)
{
    const test::TempFolder data;
    const fs::path before = data.Path() / L"copies";
    MakeCopies(before, count / 500, 500, UnixTime());
    MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.copies.folder = before.wstring();
    options.copies.cleanupDelay = std::chrono::milliseconds(0);
    options.editSettings = [&](HWND, const SettingsContext& context) {
        Settings settings = context.settings;
        settings.copyFolder = ToUtf8((data.Path() / L"new").wstring());
        return std::optional(settings);
    };
    // 削除中のフォルダーを数えると、数十ミリ秒待たされることがある。UI スレッドで数えると、アプリの停止と区別できない
    std::atomic<ptrdiff_t> left = count / 500;
    const std::jthread counter([&](const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            std::error_code error;
            ptrdiff_t found = 0;
            for (fs::directory_iterator it(before, error); !error && it != fs::directory_iterator(); it.increment(error)) ++found;
            if (!error) left = found;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    for (const bool cancel : {true, false}) {
        auto session = std::make_unique<Session>(options);
        MainWindow& window = session->Window();
        if (cancel) Expect("copies are found", session->Until([&] { return window.Copies()->Idle() && window.Copies()->Count() == static_cast<size_t>(count); }));
        const auto begin = Clock::now(); // 2回目は、起動しただけで続きを消す
        {
            const StallWatch stall(window.Handle());
            if (cancel) SendMessageW(window.Handle(), WM_COMMAND, IDC_SETTINGS, 0);
            const bool reached = session->Until([&] { return cancel ? left < count / 500 - 5 : left == 0 && window.CurrentSettings().oldFolders.empty(); });
            Judge("longest UI stall", stall.Longest(), 50, "ms");
            Expect(cancel ? "clearing starts" : "clearing continues after restart and ends", reached);
        }
        printf("     %.1f s\n", Ms(Clock::now() - begin) / 1000);
        const auto closing = Clock::now();
        session.reset();
        Judge(cancel ? "close during clearing" : "close", Ms(Clock::now() - closing), 1000, "ms");
        if (cancel) Expect("clearing stops halfway", !fs::is_empty(before)); // 閉じた後なので、直接確かめる
    }
}

// 登録したフォルダーの間の移動と、一覧モード。
void Folders(const std::vector<std::wstring>& folders)
{
    MainWindow::Options options;
    options.confirmRemove = [](HWND, size_t) { return true; };
    Session session(options);
    MainWindow& window = session.Window();
    FolderTiles& tiles = window.Tiles();
    std::optional<Clock::time_point> drawn, last; // 最初の描画と、最後の描画
    const auto complete = [&] { // 見えているタイルの画像が、すべてそろっている
        const ListPosition visible = tiles.Visible();
        for (size_t i = visible.first; i < visible.first + visible.count; ++i)
            if (!window.FindThumbnail(i)) return false;
        return visible.count > 0;
    };
    std::optional<Clock::time_point> filled;
    tiles.SetPaintObserver([&] {
        const auto now = Clock::now();
        if (!drawn) drawn = now;
        last = now;
        if (!filled && complete()) filled = now;
    });
    const auto wait = [&](const char* what, auto condition) {
        if (!session.Until(condition, std::chrono::seconds(20))) throw std::runtime_error(std::string("timed out: ") + what);
    };

    auto begin = Clock::now();
    auto opening = std::make_unique<StallWatch>(window.Handle());
    window.OpenFolders(folders);
    wait("first image", [&] { return session.ImageShown().has_value(); });
    printf("     open %zu folders: first image %.0f ms", folders.size(), Ms(*session.ImageShown() - begin));
    wait("all folders", [&] { return window.Folders().Count() == folders.size(); });
    printf(", all listed %.0f ms", Ms(Clock::now() - begin));
    wait("completion", [&] { return window.Notices().Shown().done; });
    const double openingStall = opening->Longest();
    wait("preloading", [&] { return window.Settled(); });
    printf(", preloaded %.0f ms (%.0f MB)\n", Ms(Clock::now() - begin), static_cast<double>(window.Preload().UsedBytes()) / (1 << 20));
    opening.reset();
    Judge("longest UI stall while opening", openingStall, 50, "ms");

    std::vector<double> move, open, pictures, back, select, reorder, group, menu;
    const auto step = [&](WPARAM key) {
        const std::string before = window.State().Folder();
        session.Reset();
        begin = Clock::now();
        session.Key(key);
        if (!session.Until([&] { return window.State().Folder() != before && session.ImageShown(); }, std::chrono::seconds(20))) {
            // 入力が届かなかったのか、描画されなかったのかを見分ける
            const HWND focus = GetFocus();
            wchar_t name[64] = L"none";
            if (focus) GetClassNameW(focus, name, 64);
            DWORD front = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &front);
            printf("     key %llu, moved %d, painted %d, image %d, list %d, screen %d, at %zu, ctrl %d, alt %d, focus %ls, foreground %d\n", static_cast<unsigned long long>(key),
                   window.State().Folder() != before, session.Painted().has_value(), session.ImageShown().has_value(), window.ListShown(),
                   static_cast<int>(window.State().CurrentScreen()), window.Folders().Find(window.State().Folder()).value_or(SIZE_MAX), GetKeyState(VK_CONTROL) < 0,
                   GetKeyState(VK_MENU) < 0, name, front == GetCurrentProcessId());
            throw std::runtime_error("timed out: moved");
        }
        return Ms(*session.ImageShown() - begin);
    };
    const size_t reach = std::min<size_t>(folders.size() - 1, 40);
    {
        const StallWatch stall(window.Handle());
        for (const WPARAM key : {VK_DOWN, VK_UP})
            for (size_t i = 0; i < reach; ++i) {
                move.push_back(step(key));
                const size_t here = *window.Folders().Find(window.State().Folder()), next = key == VK_DOWN ? here + 1 : here - 1;
                if (next < folders.size())
                    wait("next folder is preloaded", [&] {
                        return window.Preload().Find({window.Folders().At(next).id, window.Folders().Representative(next)}) != nullptr;
                    });
            }
        const auto toList = [&] {
            drawn.reset();
            filled.reset();
            begin = Clock::now();
            PostMessageW(window.Handle(), WM_COMMAND, IDC_LIST, 0);
            // 途中でタイルを1つだけ描くこともあるので、全体を描き終えるまでを測る
            wait("list pictures", [&] { return filled.has_value() && window.ListShown() && !GetUpdateRect(tiles.List(), nullptr, FALSE); });
            open.push_back(Ms(*drawn - begin));
            pictures.push_back(Ms(std::max(*filled, *last) - begin));
        };
        const auto inList = [&](std::vector<double>& times, auto action) {
            wait("idle list", [&] { return !GetUpdateRect(tiles.List(), nullptr, FALSE); });
            drawn.reset();
            begin = Clock::now();
            action();
            wait("list paint", [&] { return drawn.has_value() && !GetUpdateRect(tiles.List(), nullptr, FALSE); });
            times.push_back(Ms(*last - begin));
        };
        for (int i = 0; i < 30; ++i) {
            toList();
            for (const WPARAM key : {VK_DOWN, VK_NEXT, VK_PRIOR})
                inList(select, [&] { PostMessageW(tiles.List(), WM_KEYDOWN, key, 1); });
            PostMessageW(tiles.List(), WM_KEYDOWN, VK_HOME, 1);
            wait("home", [&] { return tiles.Selected() == 0; });
            inList(reorder, [&] { window.PreTranslate({tiles.List(), WM_SYSKEYDOWN, WPARAM(i % 2 ? VK_RIGHT : VK_DOWN), 1 << 29}); });
            session.Reset();
            begin = Clock::now();
            PostMessageW(tiles.List(), WM_KEYDOWN, VK_RETURN, 1);
            wait("open from list", [&] { return !window.ListShown() && session.ImageShown(); });
            back.push_back(Ms(*session.ImageShown() - begin));
        }
        toList();
        static std::optional<Clock::time_point> popup; // 右クリックメニューが出た時刻。出たら閉じる
        const HWINEVENTHOOK hook = SetWinEventHook(EVENT_SYSTEM_MENUPOPUPSTART, EVENT_SYSTEM_MENUPOPUPSTART, nullptr, [](HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
            popup = Clock::now();
            EndMenu();
        }, GetCurrentProcessId(), GetCurrentThreadId(), WINEVENT_OUTOFCONTEXT);
        for (int i = 0; i < 30; ++i) {
            popup.reset();
            begin = Clock::now();
            SendMessageW(tiles.List(), WM_CONTEXTMENU, reinterpret_cast<WPARAM>(tiles.List()), -1);
            if (!popup) throw std::runtime_error("no menu");
            menu.push_back(Ms(*popup - begin));
        }
        UnhookWinEvent(hook);
        for (int i = 0; i < 30; ++i) { // 半分のフォルダーを選んで、まとめて動かす
            std::vector<size_t> half(folders.size() / 2);
            std::iota(half.begin(), half.end(), static_cast<size_t>(i % 2));
            tiles.Select(half, half.front());
            inList(group, [&] { window.PreTranslate({tiles.List(), WM_SYSKEYDOWN, WPARAM(i % 2 ? VK_LEFT : VK_RIGHT), 1 << 29}); });
        }
        PostMessageW(tiles.List(), WM_KEYDOWN, VK_HOME, 1);
        wait("home", [&] { return tiles.Selected() == 0; });
        PostMessageW(tiles.List(), WM_KEYDOWN, VK_RETURN, 1);
        wait("open from list", [&] { return !window.ListShown() && session.ImageShown(); });
        JudgeTimes("move to the next folder", move, 100);
        JudgeTimes("open the list, first paint", open, 300);
        JudgeTimes("open the list, all pictures", pictures, 300);
        JudgeTimes("select or scroll in the list", select, 100);
        JudgeTimes("reorder", reorder, 300);
        JudgeTimes("reorder a group", group, 300);
        JudgeTimes("open the context menu", menu, 100);
        JudgeTimes("open a folder from the list", back, 300);
        Judge("longest UI stall", stall.Longest(), 50, "ms");
    }
    Judge("peak memory without preloading", session.OtherPeakMb(), 300, "MB");

    // 移動と一覧の開閉を100回。先読みの量は変わるので、それを除いて比べる。
    struct Sample { double mb; DWORD gdi, user, handles; };
    std::vector<Sample> samples;
    for (int i = 0; i < 100; ++i) {
        step(i % 2 ? VK_UP : VK_DOWN);
        PostMessageW(window.Handle(), WM_COMMAND, IDC_LIST, 0);
        wait("list", [&] { return window.ListShown(); });
        PostMessageW(tiles.List(), WM_KEYDOWN, VK_RETURN, 1);
        wait("view", [&] { return !window.ListShown(); });
        wait("settled", [&] { return window.Settled(); });
        Sample s{PrivateMb() - static_cast<double>(window.Preload().UsedBytes()) / (1 << 20), GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS),
                 GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS), 0};
        GetProcessHandleCount(GetCurrentProcess(), &s.handles);
        samples.push_back(s);
        if (i % 20 == 19) printf("     round %d: other private %.1f MB, gdi %lu, user %lu, handles %lu\n", i + 1, s.mb, s.gdi, s.user, s.handles);
    }
    const auto growth = [&samples](auto field) {
        std::vector<double> early, late;
        for (size_t i = 10; i < 30; ++i) early.push_back(static_cast<double>(samples[i].*field));
        for (size_t i = 80; i < 100; ++i) late.push_back(static_cast<double>(samples[i].*field));
        return Percentile(late, 50) - Percentile(early, 50);
    };
    Judge("other private bytes growth over 70 rounds", growth(&Sample::mb), 5, "MB");
    Judge("GDI growth", growth(&Sample::gdi), 0, "objects");
    Judge("USER growth", growth(&Sample::user), 0, "objects");
    Judge("handle growth", growth(&Sample::handles), 3, "handles");

    PostMessageW(window.Handle(), WM_COMMAND, IDC_LIST, 0);
    wait("list", [&] { return window.ListShown() && !GetUpdateRect(tiles.List(), nullptr, FALSE); });
    ListView_SetItemState(tiles.List(), -1, LVIS_SELECTED, LVIS_SELECTED);
    ListView_SetItemState(tiles.List(), 0, 0, LVIS_SELECTED);
    wait("selected", [&] { return !GetUpdateRect(tiles.List(), nullptr, FALSE); });
    begin = Clock::now();
    SendMessageW(tiles.List(), WM_KEYDOWN, VK_DELETE, 1);
    wait("removed", [&] { return window.Folders().Count() == 1 && !GetUpdateRect(tiles.List(), nullptr, FALSE); });
    Judge("remove all folders but one", Ms(Clock::now() - begin), 300, "ms");
}

// 全画面の右端の登録解除ボタンを、出してから次のフォルダーが表示されるまで。
void UnregisterEdge(const std::vector<std::wstring>& folders)
{
    std::optional<POINT> cursor;
    MainWindow::Options options;
    options.cursor = [&cursor](HWND) { return cursor; };
    Session session(options);
    MainWindow& window = session.Window();
    const auto wait = [&](const char* what, auto condition) {
        if (!session.Until(condition, std::chrono::seconds(60))) throw std::runtime_error(std::string("timed out: ") + what);
    };
    window.OpenFolders(folders);
    wait("folders", [&] { return window.Folders().Count() == folders.size() && session.ImageShown() && window.Settled(); });
    PostMessageW(window.Handle(), WM_COMMAND, IDC_FULLSCREEN, 0);
    const HWND button = window.Unregister().Handle();
    wait("fullscreen", [&] { return (GetWindowLongPtrW(window.Handle(), GWL_STYLE) & WS_POPUP) && window.Settled(); });
    const StallWatch stall(window.Handle());
    std::vector<double> show, remove;
    for (size_t left = folders.size(); left > 1; --left) {
        cursor.reset();
        wait("hidden", [&] { return !IsWindowVisible(button) && window.Settled(); });
        RECT area{};
        GetWindowRect(window.Handle(), &area);
        auto begin = Clock::now();
        cursor = POINT{area.right - 1, (area.top + area.bottom) / 2};
        wait("button", [&] { return IsWindowVisible(button) != FALSE; });
        show.push_back(Ms(Clock::now() - begin));
        session.Reset();
        begin = Clock::now();
        PostMessageW(button, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 100));
        PostMessageW(button, WM_LBUTTONUP, 0, MAKELPARAM(5, 100));
        wait("next folder", [&] { return window.Folders().Count() == left - 1 && session.ImageShown(); });
        remove.push_back(Ms(*session.ImageShown() - begin));
    }
    JudgeTimes("show the unregister button", show, 100);
    JudgeTimes("unregister, next folder shown", remove, 100);
    Judge("longest UI stall", stall.Longest(), 50, "ms");
}

// 起動してすぐに、たくさんのフォルダーをまとめて選び、一覧から外す。保存場所は、folders を繰り返して使う遅い NAS とする。
void RemoveMany(const std::vector<std::wstring>& folders, size_t count)
{
    constexpr size_t kPages = 100;
    const auto real = [&folders](const std::wstring& path) { return folders[static_cast<size_t>(std::stoi(path.substr(path.rfind(L'\\') + 1))) % folders.size()]; };
    double select = 0, remove = 0;
    const auto measure = [&](const char* name, const std::wstring& copies, size_t kept, int delay) { // delay は、起動してから外すまでの時間
        std::vector<std::wstring> names;
        for (size_t i = 0; i < count + kept; ++i) names.push_back(L"\\\\nas\\" + std::to_wstring(i));
        const test::TempFolder data;
        WriteState(data, names, names.size(), FolderOrder::Manual);
        MainWindow::Options options;
        options.stateFolder = data.Path().wstring();
        options.copies.folder = copies;
        options.confirmRemove = [](HWND, size_t) { return true; };
        options.readFolder = [&](const std::wstring& path, const std::stop_token& stop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            std::vector<PageInfo> pages = ReadFolder(real(path), stop);
            if (pages.size() > kPages) pages.erase(pages.begin() + kPages, pages.end());
            return pages;
        };
        options.pageFunctions.read = [&](const std::wstring& path, const std::stop_token& stop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const size_t slash = path.rfind(L'\\');
            return ReadImageFile(real(path.substr(0, slash)) + path.substr(slash), stop);
        };
        Session session(options);
        MainWindow& window = session.Window();
        const HWND list = window.Tiles().List();
        const auto wait = [&](const char* what, auto condition) {
            if (!session.Until(condition, std::chrono::seconds(60))) throw std::runtime_error(std::string("timed out: ") + what);
        };
        const auto pause = [&](int ms) { wait("pause", [&, begin = Clock::now()] { return Ms(Clock::now() - begin) >= ms; }); };
        wait("restored", [&] { return window.Folders().Count() == names.size(); });
        pause(delay);
        size_t read = 0;
        for (size_t i = 0; i < names.size(); ++i) read += window.Folders().At(i).pages != nullptr;
        double selected = 0, removed = 0;
        {
            const StallWatch stall(window.Handle());
            BYTE keys[256]{};
            keys[VK_CONTROL] = 0x80;
            SetKeyboardState(keys);
            SendMessageW(list, WM_KEYDOWN, 'A', 1);
            keys[VK_CONTROL] = 0;
            SetKeyboardState(keys);
            pause(300);
            selected = stall.Longest();
        }
        for (size_t i = 0; i < kept; ++i) ListView_SetItemState(list, static_cast<int>(i), 0, LVIS_SELECTED);
        if (ListView_GetSelectedCount(list) != count) throw std::runtime_error("folders were not selected");
        const auto begin = Clock::now();
        double finished = 0;
        {
            const StallWatch stall(window.Handle());
            PostMessageW(list, WM_KEYDOWN, VK_DELETE, 1);
            wait("removed", [&] { return window.Folders().Count() == kept && !GetUpdateRect(list, nullptr, FALSE); });
            finished = Ms(Clock::now() - begin);
            pause(1000); // 後から届く結果も含める
            removed = stall.Longest();
        }
        printf("     %s, %d ms after startup, %zu read: select stall %.1f ms, removed in %.1f ms, stall %.1f ms\n", name, delay, read, selected, finished, removed);
        select = std::max(select, selected);
        remove = std::max(remove, removed);
    };
    const test::TempFolder copies;
    for (const int delay : {300, 3000, 8000}) measure("no copies", {}, 1, delay);
    measure("many left", {}, count, 3000);
    for (const int delay : {8000, 300, 3000}) measure("copies", copies.Path().wstring(), 1, delay); // 1回目が作った複製を、次から使う
    Judge("longest UI stall while selecting many folders", select, 50, "ms");
    Judge("longest UI stall while removing many folders", remove, 50, "ms");
}

// 1フォルダーに 20 件ずつ付けた削除の印を、1つずつと、残り全部をまとめて外す。
void ClearMarks(size_t count)
{
    const test::TempFolder data;
    std::vector<std::wstring> names;
    std::vector<FolderRecord> records;
    for (size_t i = 0; i < count; ++i) {
        names.push_back(L"\\\\nas\\" + std::to_wstring(i));
        FolderRecord record{ToUtf8(names.back()), 1'700'000'000 + i, "10.jpg"};
        for (int page = 10; page < 30; ++page) record.marks.push_back({std::to_string(page) + ".jpg", 1000, 1});
        records.push_back(std::move(record));
    }
    WriteState(data, names, 0, FolderOrder::Manual);
    const std::string text = FormatRecords(records);
    data.Write(L"records.txt", {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
    MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.confirmClearMarks = [](HWND, size_t) { return true; };
    options.readFolder = [](const std::wstring&, const std::stop_token&) {
        std::vector<PageInfo> pages;
        for (int page = 10; page < 30; ++page) pages.push_back({std::to_string(page) + ".jpg", 1000, false, 1});
        return pages;
    };
    options.pageFunctions.read = [](const std::wstring&, const std::stop_token&) -> FileBytes { throw LoadFailure(LoadError::ReadFailed, "perf"); };
    Session session(options);
    MainWindow& window = session.Window();
    FolderTiles& tiles = window.Tiles();
    const auto wait = [&](const char* what, auto condition) {
        if (!session.Until(condition, std::chrono::seconds(60))) throw std::runtime_error(std::string("timed out: ") + what);
    };
    const auto marked = [&](size_t index) { return window.Records().Marks(window.Folders().At(index).key).size(); };
    const auto painted = [&] { return !GetUpdateRect(tiles.List(), nullptr, FALSE); };
    wait("restored", [&] { return window.Folders().Count() == count && window.Settled() && marked(0) == 20 && marked(count - 1) == 20; });
    const StallWatch stall(window.Handle());
    std::vector<double> one;
    for (size_t i = 0; i < 30 && i + 1 < count; ++i) {
        tiles.Select({i}, i);
        wait("selected", painted);
        const auto begin = Clock::now();
        PostMessageW(window.Handle(), WM_COMMAND, IDC_CLEAR_MARKS, 0);
        wait("cleared", [&] { return marked(i) == 0 && painted(); });
        one.push_back(Ms(Clock::now() - begin));
    }
    std::vector<size_t> all(count);
    std::iota(all.begin(), all.end(), size_t{0});
    tiles.Select(all, 0);
    wait("selected", painted);
    const auto begin = Clock::now();
    PostMessageW(window.Handle(), WM_COMMAND, IDC_CLEAR_MARKS, 0);
    wait("all cleared", [&] { return marked(count - 1) == 0 && painted(); });
    printf("     clear the marks of the other folders: %.1f ms\n", Ms(Clock::now() - begin));
    size_t left = 0;
    for (size_t i = 0; i < count; ++i) left += marked(i);
    Expect("no marks are left", left == 0);
    wait("saved", [&, saved = Clock::now()] { return Ms(Clock::now() - saved) > 1000; }); // 後から行う保存も含める
    JudgeTimes("clear the marks of a folder", one, 100);
    Judge("longest UI stall", stall.Longest(), 50, "ms");
}

bool WaitForDialog(const std::function<bool()>& condition)
{
    const auto begin = Clock::now();
    while (!condition()) {
        if (Ms(Clock::now() - begin) > 10000) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    return true;
}

HWND FindOwnDialog()
{
    HWND dialog = nullptr;
    while ((dialog = FindWindowExW(nullptr, dialog, L"#32770", nullptr)) != nullptr) {
        DWORD id = 0;
        GetWindowThreadProcessId(dialog, &id);
        if (id == GetCurrentProcessId() && IsWindowVisible(dialog)) break;
    }
    return dialog;
}

// 別のスレッドから操作し、その間、このスレッドは画面の処理を続ける
bool Operate(Session& session, const std::function<bool()>& action)
{
    std::atomic<bool> done = false, ok = false;
    std::jthread user([&] {
        ok = action();
        done = true;
    });
    session.Until([&] { return done.load(); }, std::chrono::seconds(120));
    return ok.load();
}

// 記録が1万件あるときの、並べ替えと、並べ直しを伴う一覧の表示。
void Sort(const std::vector<std::wstring>& folders)
{
    const test::TempFolder data;
    WriteState(data, folders, 10000, FolderOrder::Manual);
    MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(100); // 記録の保存も、計測の間に行わせる
    options.viewDelay = std::chrono::milliseconds(0);
    uint64_t clock = 1'800'000'000;
    options.now = [&clock] { return ++clock; };
    Session session(options);
    MainWindow& window = session.Window();
    FolderTiles& tiles = window.Tiles();
    const StallWatch stall(window.Handle()); // 記録を読み終えた後の処理も含める
    std::optional<Clock::time_point> drawn, filled;
    tiles.SetPaintObserver([&] {
        const auto now = Clock::now();
        if (!drawn) drawn = now;
        const ListPosition visible = tiles.Visible();
        bool complete = visible.count > 0;
        for (size_t i = visible.first; complete && i < visible.first + visible.count; ++i) complete = window.FindThumbnail(i) != nullptr;
        if (complete && !filled) filled = now;
    });
    const auto wait = [&](const char* what, auto condition) {
        if (!session.Until(condition, std::chrono::seconds(60))) throw std::runtime_error(std::string("timed out: ") + what);
    };
    const auto sorted = [&](FolderOrder order) {
        for (size_t i = 1; i < window.Folders().Count(); ++i) {
            const FolderEntry &a = window.Folders().At(i - 1), &b = window.Folders().At(i);
            const uint64_t before = window.Records().ViewedAt(a.key), after = window.Records().ViewedAt(b.key);
            if (order == FolderOrder::Manual ? a.manual > b.manual : order == FolderOrder::Newest ? before < after : before > after) return false;
        }
        return window.Folders().Count() == folders.size();
    };
    wait("restored", [&] { return window.Folders().Count() == folders.size() && window.Settled(); });
    printf("     %zu folders, %zu records\n", folders.size(), window.Records().Count());

    std::vector<double> sort, sortPictures, open, openPictures;
    bool ok = true;
    const auto measure = [&](std::vector<double>& first, std::vector<double>& pictures, auto action) {
        wait("idle list", [&] { return !GetUpdateRect(tiles.List(), nullptr, FALSE); });
        drawn.reset();
        filled.reset();
        const auto begin = Clock::now();
        action();
        drawn.reset(); // その場で処理する操作では、終わった後の描画を数える
        filled.reset();
        wait("list pictures", [&] { return filled.has_value(); });
        first.push_back(Ms(*drawn - begin));
        pictures.push_back(Ms(*filled - begin));
    };
    for (int i = 0; i < 33; ++i) {
        const FolderOrder order = i % 3 == 0 ? FolderOrder::Newest : i % 3 == 1 ? FolderOrder::Oldest : FolderOrder::Manual;
        measure(sort, sortPictures, [&] { PostMessageW(window.Handle(), WM_COMMAND, IDC_ORDER_MANUAL + static_cast<int>(order), 0); });
        ok = ok && window.CurrentSettings().order == order && sorted(order);
    }
    PostMessageW(window.Handle(), WM_COMMAND, IDC_ORDER_NEWEST, 0);
    for (int i = 0; i < 30; ++i) {
        PostMessageW(tiles.List(), WM_KEYDOWN, VK_END, 1);
        wait("end", [&] { return tiles.Selected() + 1 == folders.size(); });
        const std::string key = window.Folders().At(folders.size() - 1).key;
        session.Reset();
        PostMessageW(tiles.List(), WM_KEYDOWN, VK_RETURN, 1);
        wait("open from list", [&] { return !window.ListShown() && session.ImageShown(); });
        const uint64_t before = clock;
        wait("viewed", [&] { return clock != before || window.Records().ViewedAt(key) >= 1'800'000'000; });
        measure(open, openPictures, [&] { PostMessageW(window.Handle(), WM_COMMAND, IDC_LIST, 0); });
        ok = ok && window.Folders().At(0).key == key && sorted(FolderOrder::Newest);
    }
    Expect("the order is correct", ok);

    // 評価は、選んだすべてのフォルダーに付ける。絞り込みでは、半分のフォルダーを隠して戻す。
    std::vector<double> rate, filter, filterPictures;
    const auto select = [&](size_t step) {
        std::vector<size_t> indices;
        for (size_t i = 0; i < folders.size(); i += step) indices.push_back(i);
        tiles.Select(indices, 0);
    };
    select(1);
    for (int i = 0; i < 30; ++i) {
        std::vector<double> unused;
        measure(rate, unused, [&] { PostMessageW(tiles.List(), WM_KEYDOWN, i % 2 ? '1' : '2', 1); });
    }
    select(2);
    window.Rate(5);
    FolderFilter five;
    five.ratings.Add(5);
    bool filtered = true;
    for (int i = 0; i < 30; ++i) {
        measure(filter, filterPictures, [&] { window.SetFilter(i % 2 ? FolderFilter() : five); });
        filtered = filtered && window.Folders().Shown() == (i % 2 ? folders.size() : (folders.size() + 1) / 2);
    }
    Expect("the filter shows the rated folders", filtered);

    // 最終閲覧日時でも、半分のフォルダーを隠して戻す
    std::vector<double> viewed, viewedPictures;
    size_t old = 0;
    for (size_t i = 0; i < folders.size(); ++i) {
        const std::string& path = window.Folders().At(i).path;
        const_cast<FolderRecords&>(window.Records()).SetViewed(path, i % 2 ? clock : 1'700'000'000, "1.jpg");
        old += i % 2 == 0;
    }
    filtered = true;
    for (int i = 0; i < 30; ++i) {
        measure(viewed, viewedPictures, [&] { window.SetFilter(i % 2 ? FolderFilter() : FolderFilter{{}, ViewedFilter::NotWithin, 30}); });
        filtered = filtered && window.Folders().Shown() == (i % 2 ? folders.size() : old);
    }
    Expect("the filter shows the folders not viewed lately", filtered);

    // 絞り込みの画面を開く。条件を変えて、件数を出し直す
    std::vector<double> dialogOpen, count;
    const bool operated = Operate(session, [&] {
        HWND dialog = nullptr;
        const auto done = [&] { return !GetUpdateRect(dialog, nullptr, FALSE); };
        for (int i = 0; i < 33; ++i) {
            const auto begin = Clock::now();
            PostMessageW(window.Handle(), WM_COMMAND, IDC_FILTER, 0);
            if (!WaitForDialog([&] { return (dialog = FindOwnDialog()) != nullptr; }) || !WaitForDialog(done)) return false;
            SendMessageW(dialog, WM_NULL, 0, 0);
            if (i >= 3) dialogOpen.push_back(Ms(Clock::now() - begin));
            const auto change = Clock::now();
            SendMessageW(GetDlgItem(dialog, i % 2 ? IDC_FILTER_NEVER : IDC_FILTER_NOT_WITHIN), BM_CLICK, 0, 0);
            if (!WaitForDialog(done)) return false;
            if (i >= 3) count.push_back(Ms(Clock::now() - change));
            PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
            if (!WaitForDialog([&] { return !IsWindow(dialog) && IsWindowEnabled(window.Handle()); })) return false;
        }
        return true;
    });
    Expect("the filter dialog works", operated);
    JudgeTimes("rate all folders, first paint", rate, 100);
    JudgeTimes("filter, first paint", filter, 300);
    JudgeTimes("filter, all pictures", filterPictures, 300);
    JudgeTimes("filter by last viewed, first paint", viewed, 300);
    JudgeTimes("filter by last viewed, all pictures", viewedPictures, 300);
    JudgeTimes("open the filter dialog", dialogOpen, 100);
    JudgeTimes("change a condition in the dialog", count, 100);
    JudgeTimes("sort, first paint", sort, 300);
    JudgeTimes("sort, all pictures", sortPictures, 300);
    JudgeTimes("open the sorted list, first paint", open, 300);
    JudgeTimes("open the sorted list, all pictures", openPictures, 300);
    Judge("longest UI stall", stall.Longest(), 50, "ms");
    Judge("peak memory without preloading", session.OtherPeakMb(), 300, "MB");
}

// 再読み込みと、応答しない保存場所。\\nas\名前 を parent の中のフォルダーに読み替え、途中から応答を止める。
// 履歴の画面。開く、選ぶ、スクロール、すべて消す、期限の過ぎた記録を消す。
void HistoryScreen(const std::vector<std::wstring>& folders, size_t records)
{
    uint64_t clock = 1'600'100'000; // WriteState の記録が、どれも期限内になる時刻
    const auto optionsOf = [&](const test::TempFolder& data) {
        MainWindow::Options options;
        options.stateFolder = data.Path().wstring();
        options.now = [&clock] { return clock; };
        options.confirmClear = [](HWND, size_t) { return true; };
        return options;
    };
    const auto& wait = WaitForDialog;
    const auto& find = FindOwnDialog;
    const auto drawn = [](HWND window) { return !GetUpdateRect(window, nullptr, FALSE); };
    const auto operate = [](Session& session, const auto& action) { return Operate(session, action); };
    const auto openScreen = [&](HWND window, HWND& dialog) {
        PostMessageW(window, WM_COMMAND, IDC_HISTORY, 0);
        const bool ok = wait([&] { return (dialog = find()) != nullptr; }) && wait([&] { return drawn(dialog) && drawn(GetDlgItem(dialog, IDC_HISTORY_LIST)); });
        SendMessageW(dialog, WM_NULL, 0, 0);
        return ok;
    };
    const auto close = [&](HWND window, HWND dialog) {
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        return wait([&] { return !IsWindow(dialog) && IsWindowEnabled(window); });
    };

    struct Sample { double mb; DWORD gdi, user, handles; };
    std::vector<Sample> samples;
    std::vector<double> open, move, all, clear;
    {
        const test::TempFolder data;
        WriteState(data, folders, records, FolderOrder::Manual);
        Session session(optionsOf(data));
        MainWindow& main = session.Window();
        const HWND window = main.Handle();
        if (!session.Until([&] { return main.Folders().Count() == folders.size() && main.Settled() && main.Records().Count() == records; })) throw std::runtime_error("timed out: restored");
        printf("     %zu folders, %zu records\n", folders.size(), records);
        const bool ok = operate(session, [&] {
            HWND dialog = nullptr;
            for (int i = 0; i < 100; ++i) {
                const auto begin = Clock::now();
                if (!openScreen(window, dialog)) return false;
                if (i >= 3) open.push_back(Ms(Clock::now() - begin));
                if (SendMessageW(GetDlgItem(dialog, IDC_HISTORY_LIST), LVM_GETITEMCOUNT, 0, 0) != static_cast<LRESULT>(records) || !close(window, dialog)) return false;
                Sample s{PrivateMb(), GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS), 0};
                GetProcessHandleCount(GetCurrentProcess(), &s.handles);
                samples.push_back(s);
            }
            if (!openScreen(window, dialog)) return false;
            const HWND list = GetDlgItem(dialog, IDC_HISTORY_LIST), openButton = GetDlgItem(dialog, IDOK);
            const auto focused = [list] { return SendMessageW(list, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_FOCUSED); };
            for (int i = 0; i < 33; ++i) {
                const WPARAM key = records < 1000 ? (i / 15 % 2 ? VK_UP : VK_DOWN) : i % 2 ? VK_NEXT : VK_DOWN;
                const LRESULT before = focused();
                const auto begin = Clock::now();
                PostMessageW(list, WM_KEYDOWN, key, 1);
                if (!wait([&] { return focused() != before && drawn(list); })) return false;
                if (i >= 3) move.push_back(Ms(Clock::now() - begin));
            }
            LVITEMW state{};
            state.stateMask = LVIS_SELECTED;
            for (int i = 0; i < 33; ++i) {
                state.state = 0;
                SendMessageW(list, LVM_SETITEMSTATE, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(&state));
                state.state = LVIS_SELECTED;
                SendMessageW(list, LVM_SETITEMSTATE, 0, reinterpret_cast<LPARAM>(&state));
                if (!wait([&] { return IsWindowEnabled(openButton) && drawn(list); })) return false;
                const auto begin = Clock::now();
                SendMessageW(list, LVM_SETITEMSTATE, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(&state)); // Ctrl+A と同じ
                if (!wait([&] { return !IsWindowEnabled(openButton) && drawn(list); })) return false;
                if (i >= 3) all.push_back(Ms(Clock::now() - begin));
            }
            return close(window, dialog);
        });
        Expect("history screen works", ok);
        Judge("peak memory without preloading", session.OtherPeakMb(), 300, "MB");
    }
    bool cleared = true;
    for (int i = 0; i < 33; ++i) {
        const test::TempFolder data;
        WriteState(data, {}, records, FolderOrder::Manual); // フォルダーの読み込みは含めない
        Session session(optionsOf(data));
        MainWindow& main = session.Window();
        cleared &= session.Until([&] { return main.Records().Count() == records; }) && operate(session, [&] {
            HWND dialog = nullptr;
            if (!openScreen(main.Handle(), dialog)) return false;
            const HWND list = GetDlgItem(dialog, IDC_HISTORY_LIST);
            const auto begin = Clock::now();
            PostMessageW(dialog, WM_COMMAND, IDC_HISTORY_CLEAR, 0);
            const bool ok = wait([&] { return SendMessageW(list, LVM_GETITEMCOUNT, 0, 0) == 0 && !IsWindowEnabled(GetDlgItem(dialog, IDC_HISTORY_CLEAR)) && drawn(list); });
            if (i >= 3) clear.push_back(Ms(Clock::now() - begin));
            return close(main.Handle(), dialog) && ok;
        }) && main.Records().Count() == 0;
    }
    Expect("history is cleared", cleared);
    {
        const test::TempFolder data;
        WriteState(data, folders, records, FolderOrder::Manual);
        clock = 1'900'000'000;
        Session session(optionsOf(data));
        MainWindow& main = session.Window();
        const StallWatch stall(main.Handle());
        Expect("expired records are removed", session.Until([&] { return main.Folders().Count() == folders.size() && main.Records().Count() == std::min(records, folders.size()) && main.Settled(); }));
        session.Until([] { return false; }, std::chrono::seconds(6)); // 記録の保存も含める
        Judge("longest UI stall while expiring", stall.Longest(), 50, "ms");
    }
    JudgeTimes("open history", open, 100);
    JudgeTimes("select and scroll", move, 100);
    JudgeTimes("select all", all, 100);
    JudgeTimes("delete all", clear, 300);
    const auto growth = [&samples](auto field) {
        const auto median = [&](size_t from, size_t to) {
            std::vector<double> values;
            for (size_t i = from; i < std::min(to, samples.size()); ++i) values.push_back(static_cast<double>(samples[i].*field));
            return Percentile(values, 50);
        };
        return median(80, 100) - median(10, 30);
    };
    Judge("private bytes growth over 70 cycles", growth(&Sample::mb), 5, "MB");
    Judge("GDI growth", growth(&Sample::gdi), 0, "objects");
    Judge("USER growth", growth(&Sample::user), 0, "objects");
    Judge("handle growth", growth(&Sample::handles), 3, "handles");
}

void Reload(const fs::path& parent, size_t count)
{
    struct Place {
        std::wstring root;
        std::atomic<bool> stuck = false;
        const UniqueHandle release{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        std::wstring Answer(const std::wstring& path) const
        {
            if (stuck) WaitForSingleObject(release.Get(), 60000); // 中止の要求にも応じない、最も悪い場合
            return root + path.substr(5);
        }
    };
    const auto place = std::make_shared<Place>();
    place->root = parent.wstring();
    std::vector<std::wstring> paths;
    for (const std::wstring& folder : Subfolders(parent, count)) paths.push_back(L"\\\\nas\\" + fs::path(folder).filename().wstring());
    MainWindow::Options options;
    options.readFolder = [place](const std::wstring& path, const std::stop_token& stop) { return ReadFolder(place->Answer(path), stop); };
    options.pageFunctions.read = [place](const std::wstring& path, const std::stop_token& stop) { return ReadImageFile(place->Answer(path), stop); };
    std::vector<double> move, flip, list, select, cancel, cancelPage;
    const auto session = std::make_unique<Session>(options);
    {
        MainWindow& window = session->Window();
        FolderTiles& tiles = window.Tiles();
        std::optional<Clock::time_point> drawn;
        tiles.SetPaintObserver([&] { if (!drawn) drawn = Clock::now(); });
        const auto wait = [&](const char* what, auto condition) {
            if (!session->Until(condition, std::chrono::seconds(20))) throw std::runtime_error(std::string("timed out: ") + what);
        };
        window.OpenFolders(paths);
        wait("all folders", [&] { return window.Folders().Count() == paths.size() && window.Settled(); });

        struct Sample { double mb; DWORD gdi, user, handles; };
        std::vector<Sample> samples;
        std::vector<double> reload;
        const int rounds = count > 100 ? 10 : 100;
        const StallWatch stall(window.Handle());
        for (int i = 0; i < rounds; ++i) {
            const auto begin = Clock::now();
            PostMessageW(window.Handle(), WM_COMMAND, IDC_RELOAD_ALL, 0);
            wait("reload starts", [&] { return !window.Settled(); });
            wait("reload", [&] { return window.Settled(); });
            reload.push_back(Ms(Clock::now() - begin));
            Sample s{PrivateMb() - static_cast<double>(window.Preload().UsedBytes()) / (1 << 20), GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS),
                     GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS), 0};
            GetProcessHandleCount(GetCurrentProcess(), &s.handles);
            samples.push_back(s);
        }
        printf("     reload %zu folders: n=%zu median %.0f p95 %.0f max %.0f ms\n", paths.size(), reload.size(), Percentile(reload, 50),
               Percentile(reload, 95), Percentile(reload, 100));
        Expect("no folder failed", [&] {
            for (size_t i = 0; i < window.Folders().Count(); ++i)
                if (window.Folders().At(i).error != LoadError::None) return false;
            return true;
        }());
        Judge("longest UI stall while reloading", stall.Longest(), 50, "ms");
        if (rounds >= 100) {
            const auto growth = [&samples](auto field) {
                std::vector<double> early, late;
                for (size_t i = 10; i < 30; ++i) early.push_back(static_cast<double>(samples[i].*field));
                for (size_t i = 80; i < 100; ++i) late.push_back(static_cast<double>(samples[i].*field));
                return Percentile(late, 50) - Percentile(early, 50);
            };
            Judge("other private bytes growth over 70 reloads", growth(&Sample::mb), 5, "MB");
            Judge("GDI growth", growth(&Sample::gdi), 0, "objects");
            Judge("USER growth", growth(&Sample::user), 0, "objects");
            Judge("handle growth", growth(&Sample::handles), 3, "handles");
        }

        // 登録済みのフォルダーをすべて渡し、出た知らせを閉じる
        std::vector<double> again, dismiss;
        const StallWatch adding(window.Handle());
        for (int i = 0; i < 30; ++i) {
            const auto begin = Clock::now();
            window.OpenFolders(paths);
            wait("notice", [&] { return window.Notices().Visible() && !GetUpdateRect(window.Notices().Handle(), nullptr, FALSE); });
            again.push_back(Ms(Clock::now() - begin));
            wait("idle", [&] { return window.Settled(); });
            const auto close = Clock::now();
            PostMessageW(window.Handle(), WM_COMMAND, IDC_DISMISS, 0);
            wait("closed", [&] { return !window.Notices().Visible() && !GetUpdateRect(window.View().Handle(), nullptr, FALSE); });
            dismiss.push_back(Ms(Clock::now() - close));
        }
        JudgeTimes("announce the folders already listed", again, 100);
        JudgeTimes("close the notice", dismiss, 100);
        Judge("longest UI stall while adding listed folders", adding.Longest(), 50, "ms");
    }
    {
        MainWindow& window = session->Window();
        FolderTiles& tiles = window.Tiles();
        std::optional<Clock::time_point> drawn;
        tiles.SetPaintObserver([&] { if (!drawn) drawn = Clock::now(); });
        const auto wait = [&](const char* what, auto condition) {
            if (!session->Until(condition, std::chrono::seconds(20))) throw std::runtime_error(std::string("timed out: ") + what);
        };
        puts("     the location stops responding");
        place->stuck = true;
        const StallWatch stall(window.Handle());
        const auto button = [&]() -> HWND {
            const HWND found = GetDlgItem(window.Notices().Handle(), IDC_CANCEL_LOADING);
            return IsWindowVisible(found) ? found : nullptr;
        };
        const auto key = [&](std::vector<double>& times, WPARAM code) {
            wait("idle view", [&] { return !GetUpdateRect(window.View().Handle(), nullptr, FALSE); });
            const ViewerState& state = window.State();
            const std::string folder = state.Folder();
            const size_t page = state.Position().Index();
            // 用意できていれば画像、なければ「読み込み中」が表示されるまで。同じ画像に戻ると描画されないので、表示の内容で判断する
            // 直前の画像を描き直すことがあるので、最後の描画までを測る
            std::optional<Clock::time_point> last;
            session->observer = [&last](bool, Clock::time_point now) { last = now; };
            const auto begin = Clock::now();
            session->Key(code);
            wait("reaction", [&] {
                if (state.Folder() == folder && state.Position().Index() == page) return false;
                wchar_t line[100]{};
                GetWindowTextW(window.View().Handle(), line, 100);
                const bool image = std::wstring_view(line).ends_with(L".jpg");
                return image == (state.CurrentScreen() == Screen::Page) && !GetUpdateRect(window.View().Handle(), nullptr, FALSE);
            });
            session->observer = nullptr;
            times.push_back(Ms(last.value_or(Clock::now()) - begin));
        };
        for (int i = 0; i < 30; ++i) {
            // すべて再読み込みを始めたまま操作し、中止する
            PostMessageW(window.Handle(), WM_COMMAND, IDC_RELOAD_ALL, 0);
            wait("cancel button", [&] { return button() != nullptr; });
            key(move, i % 2 ? VK_UP : VK_DOWN);
            key(flip, VK_RIGHT);
            key(flip, VK_LEFT);
            drawn.reset();
            auto begin = Clock::now();
            PostMessageW(window.Handle(), WM_COMMAND, IDC_LIST, 0);
            wait("list", [&] { return drawn.has_value(); });
            list.push_back(Ms(*drawn - begin));
            wait("idle list", [&] { return !GetUpdateRect(tiles.List(), nullptr, FALSE); });
            drawn.reset();
            begin = Clock::now();
            PostMessageW(tiles.List(), WM_KEYDOWN, i % 2 ? VK_LEFT : VK_RIGHT, 1);
            wait("select", [&] { return drawn.has_value(); });
            select.push_back(Ms(*drawn - begin));
            wait("cancel button in the list", [&] { return button() != nullptr; });
            begin = Clock::now();
            PostMessageW(button(), BM_CLICK, 0, 0);
            wait("reload is cancelled", [&] { return button() == nullptr; });
            cancel.push_back(Ms(Clock::now() - begin));
            PostMessageW(tiles.List(), WM_KEYDOWN, VK_RETURN, 1);
            wait("view", [&] { return !window.ListShown(); });
        }
        JudgeTimes("unresponsive: move to the next folder", move, 100);
        JudgeTimes("unresponsive: flip, first paint", flip, 100);
        JudgeTimes("unresponsive: open the list", list, 300);
        JudgeTimes("unresponsive: select in the list", select, 100);
        JudgeTimes("unresponsive: cancel reloading", cancel, 1000);
        Judge("unresponsive: longest UI stall", stall.Longest(), 50, "ms");
        Judge("peak memory without preloading", session->OtherPeakMb(), 300, "MB");
        tiles.SetPaintObserver(nullptr);
    }
    {
        // 先読みのない状態で開き、読めないページの読み込みを中止する
        MainWindow::Options slow = options;
        slow.slowDelay = std::chrono::milliseconds(150); // 中止のボタンが出るまで、毎回10秒待たない
        const auto fresh = std::make_shared<Place>();
        fresh->root = place->root;
        slow.readFolder = [fresh](const std::wstring& path, const std::stop_token& stop) { return ReadFolder(fresh->root + path.substr(5), stop); };
        slow.pageFunctions.read = [fresh](const std::wstring& path, const std::stop_token& stop) { return ReadImageFile(fresh->Answer(path), stop); };
        fresh->stuck = true;
        auto other = std::make_unique<Session>(slow);
        MainWindow& window = other->Window();
        window.OpenFolders({paths.front()});
        for (int i = 0; i < 30; ++i) {
            const auto button = [&] { return GetDlgItem(window.Notices().Handle(), IDC_CANCEL_LOADING); };
            if (!other->Until([&] { return window.State().CurrentScreen() == Screen::Loading && IsWindowVisible(button()); }, std::chrono::seconds(20)))
                throw std::runtime_error("timed out: loading page");
            const auto begin = Clock::now();
            PostMessageW(button(), BM_CLICK, 0, 0);
            if (!other->Until([&] { return window.State().CurrentScreen() == Screen::Error; }, std::chrono::seconds(20)))
                throw std::runtime_error("timed out: cancel page");
            cancelPage.push_back(Ms(Clock::now() - begin));
            other->Key(i % 2 ? VK_LEFT : VK_RIGHT);
        }
        JudgeTimes("unresponsive: cancel loading a page", cancelPage, 1000);
        const auto begin = Clock::now();
        other.reset();
        Judge("unresponsive: close", Ms(Clock::now() - begin), 1000, "ms");
        SetEvent(fresh->release.Get());
    }
    SetEvent(place->release.Get());
}

// キーを押し続けたときと同じ間隔で入力を送る。
class KeyRepeat {
public:
    KeyRepeat(HWND window, WPARAM key, int count)
        : thread_([=, this](const std::stop_token& stop) {
              auto next = Clock::now();
              for (int i = 0; i < count && !stop.stop_requested(); ++i) {
                  std::this_thread::sleep_until(next += std::chrono::microseconds(33333));
                  sent_.store(Clock::now().time_since_epoch().count());
                  PostMessageW(window, WM_KEYDOWN, key, 1);
              }
          }) {}
    Clock::time_point LastSent() const { return Clock::time_point(Clock::duration(sent_.load())); }

private:
    std::atomic<Clock::rep> sent_ = 0;
    std::jthread thread_;
};

void Hold(const fs::path& folder, Size area, uint64_t limitMb, int threads)
{
    printf("     view %ux%u, limit %llu MB, decode threads %d (0 = default)\n", area.width, area.height, limitMb, threads);
    Session session({limitMb << 20, std::chrono::seconds(60), threads}, area);
    const ViewerState& state = session.Window().State();
    Expect("folder opens", session.Open(folder));
    constexpr int kPages = 150;
    int loading = 0;
    size_t shown = 0, last = 0, reduced = 0;
    std::vector<double> latency;
    std::optional<KeyRepeat> keys;
    session.observer = [&](bool image, Clock::time_point now) {
        if (!image) ++loading;
        const size_t page = state.Position().Index();
        if (!image || page == last || state.CurrentScreen() != Screen::Page) return;
        last = page;
        ++shown;
        latency.push_back(Ms(now - keys->LastSent()));
        const auto picture = session.Window().FindImage(page);
        reduced += picture && picture->size != Fit(picture->sourceSize, area);
    };
    {
        const StallWatch stall(session.Window().Handle());
        keys.emplace(session.Window().View().Handle(), VK_RIGHT, kPages); // 開いた直後から押し続ける
        Expect("reaches the last page", session.Until([&] { return state.Position().Index() == kPages; }));
        Expect("last page is shown", session.Until([&] { return last == kPages; }));
        Judge("longest UI stall", stall.Longest(), 50, "ms");
    }
    Judge("loading screens", loading, 0, "times");
    printf("     shown %zu of %d pages, reduced quality %zu, last input to paint median %.1f p95 %.1f ms\n", shown, kPages, reduced,
           Percentile(latency, 50), Percentile(latency, 95));
    session.observer = nullptr;
    Expect("quality is restored", session.Until([&] {
        const auto picture = session.Window().FindImage(kPages);
        return picture && picture->size == Fit(picture->sourceSize, area);
    }, std::chrono::seconds(5)));
    // 表示中の1枚と、その元ファイルは上限の例外
    const double allowed = static_cast<double>(session.Window().MemoryLimit() + DecodedBytes(area)) + (4 << 20);
    Judge("peak preload", static_cast<double>(session.Window().Preload().PeakBytes()) / (1 << 20), allowed / (1 << 20), "MB");
    Judge("peak memory without preloading", session.OtherPeakMb(), 300, "MB");
}

// 小さい画像を引き伸ばしたときの、めくりと先読みの量
void Stretch(Size area)
{
    const test::TempFolder folder;
    constexpr int kPages = 60;
    for (int i = 0; i < kPages; ++i) folder.Write(std::to_wstring(i) + L".jpg", test::MakeJpeg(800, 600));
    Session session({}, area);
    MainWindow& window = session.Window();
    const auto wait = [&](const char* what, auto condition) {
        if (!session.Until(condition, std::chrono::seconds(10))) throw std::runtime_error(std::string("timed out: ") + what);
    };
    Expect("folder opens", session.Open(folder.Path()));
    wait("preloading", [&] { return window.Settled(); });
    const uint64_t before = window.Preload().UsedBytes();
    for (const bool stretch : {false, true}) {
        std::vector<double> flip;
        if (stretch) {
            session.Reset();
            const auto begin = Clock::now();
            PostMessageW(window.Handle(), WM_COMMAND, IDC_STRETCH, 0);
            wait("stretched", [&] { return session.ImageShown() && window.View().ZoomState().Stretch(); });
            Judge("switch stretching on", Ms(*session.ImageShown() - begin), 100, "ms");
        }
        const StallWatch stall(window.Handle());
        for (int i = 1; i < 2 * kPages - 1; ++i) {
            session.Reset();
            const auto begin = Clock::now();
            session.Key(i < kPages ? VK_RIGHT : VK_LEFT);
            wait("flip", [&] { return session.ImageShown().has_value(); });
            flip.push_back(Ms(*session.ImageShown() - begin));
        }
        JudgeTimes(stretch ? "flip small images, stretched" : "flip small images", flip, 100);
        Judge("longest UI stall", stall.Longest(), 50, "ms");
        wait("settled", [&] { return window.Settled(); });
    }
    Judge("extra preloading by stretching", (static_cast<double>(window.Preload().UsedBytes()) - static_cast<double>(before)) / (1 << 20), 1, "MB");
}

void ZoomAndJump(const fs::path& folder, Size area)
{
    Session session({}, area);
    ImageView& view = session.Window().View();
    std::vector<double> jump, zoom, detail, pan;
    const auto wait = [&](const char* what, auto condition) {
        if (!session.Until(condition, std::chrono::seconds(10))) throw std::runtime_error(std::string("timed out: ") + what);
    };
    for (int i = 0; i < 30; ++i) {
        session.Open(folder); // 直後は、末尾がまだ読まれていない
        session.Reset();
        const auto begin = Clock::now();
        session.Key(VK_END);
        wait("first paint after jump", [&] { return session.Painted().has_value(); });
        jump.push_back(Ms(*session.Painted() - begin));
        session.Settle();
    }
    wait("preloading", [&] { return session.Window().Preload().Idle(); });
    for (int i = 0; i < 30; ++i) {
        session.Reset();
        auto begin = Clock::now();
        PostMessageW(view.Handle(), WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, 2 * WHEEL_DELTA), 0);
        wait("paint after zoom", [&] { return session.Painted().has_value(); });
        zoom.push_back(Ms(*session.Painted() - begin));
        wait("sharp image", [&] { return !view.WantedDetail(); });
        detail.push_back(Ms(Clock::now() - begin));
        PostMessageW(view.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(500, 500));
        wait("idle before pan", [&] { return !GetUpdateRect(view.Handle(), nullptr, FALSE); });
        session.Reset();
        begin = Clock::now();
        PostMessageW(view.Handle(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(520, 510));
        wait("paint after pan", [&] { return session.Painted().has_value(); });
        pan.push_back(Ms(*session.Painted() - begin));
        PostMessageW(view.Handle(), WM_LBUTTONUP, 0, MAKELPARAM(520, 510));
        view.ZoomBy(-10);
        session.Reset();
        wait("paint after reset", [&] { return session.Painted().has_value(); });
    }
    JudgeTimes("jump to an unread page, first paint", jump, 100);
    JudgeTimes("zoom", zoom, 100);
    JudgeTimes("zoomed image becomes sharp", detail, 300);
    JudgeTimes("pan", pan, 100);
    Judge("peak memory without preloading", session.OtherPeakMb(), 300, "MB");
}

void Cycles(const fs::path& folder, int count = 100)
{
    struct Sample { double mb; DWORD gdi, user, handles; };
    std::vector<Sample> samples;
    for (int i = 1; i <= count; ++i) {
        {
            Session session;
            if (!session.Open(folder)) Expect("folder opens", false);
            for (int k = 0; k < 3; ++k) {
                session.Reset();
                session.Key(VK_RIGHT);
                session.Until([&] { return session.ImageShown().has_value(); });
            }
        }
        Sample s{PrivateMb(), GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS), 0};
        GetProcessHandleCount(GetCurrentProcess(), &s.handles);
        samples.push_back(s);
        if (i % 10 == 0) printf("     cycle %d: private %.1f MB, gdi %lu, user %lu, handles %lu\n", i, s.mb, s.gdi, s.user, s.handles);
    }
    // 揺れを除くため、10〜30 回目と、最後の 20 回の中央値を比べる。
    const auto growth = [&samples](auto field) {
        const auto median = [&](size_t from, size_t to) {
            std::vector<double> values;
            for (size_t i = from; i < to; ++i) values.push_back(static_cast<double>(samples[i].*field));
            return Percentile(values, 50);
        };
        return median(samples.size() - 20, samples.size()) - median(10, 30);
    };
    printf("     %d cycles\n", count);
    Judge("private bytes growth", growth(&Sample::mb), 5, "MB");
    Judge("GDI growth", growth(&Sample::gdi), 0, "objects");
    Judge("USER growth", growth(&Sample::user), 0, "objects");
    Judge("handle growth", growth(&Sample::handles), 3, "handles");
}

void MakeFolder(const fs::path& folder, int count)
{
    if (fs::exists(folder / (std::to_wstring(count) + L".jpg"))) return;
    fs::create_directories(folder);
    const std::vector<uint8_t> image = test::MakeJpeg(64, 48);
    std::vector<std::jthread> threads;
    constexpr int kThreads = 8;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            for (int i = count - t; i > 0; i -= kThreads) // 最後の番号を最後に書き、途中で止まったら作り直す
                if (i != count)
                    std::ofstream(folder / (std::to_wstring(i) + L".jpg"), std::ios::binary)
                        .write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
        });
    threads.clear();
    std::ofstream(folder / (std::to_wstring(count) + L".jpg"), std::ios::binary)
        .write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
}

// count 枚のうち、10枚に1枚を残して印を付けておき、まとめて消す。ごみ箱は使わない(利用者のごみ箱を埋めないため)。
void DeleteImages(int count)
{
    const test::TempFolder data, folder;
    MakeFolder(folder.Path(), count);
    FolderRecord record{ToUtf8(folder.Path().wstring())};
    for (const PageInfo& page : ReadFolder(folder.Path().wstring(), {}))
        if (!page.name.ends_with("0.jpg")) record.marks.push_back({page.name, page.bytes, page.modified});
    std::ranges::sort(record.marks, {}, &FileMark::name);
    const size_t marked = record.marks.size(), left = static_cast<size_t>(count) - marked;
    WriteState(data, {folder.Path().wstring()}, 0, FolderOrder::Manual);
    const std::string text = FormatRecords({record});
    data.Write(L"records.txt", {reinterpret_cast<const uint8_t*>(text.data()), text.size()});

    MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.planDeletion = [](const std::wstring& path, const std::vector<FileMark>& marks, const std::stop_token& stop) {
        DeletionPlan plan = PlanDeletion(path, marks, stop);
        plan.method = DeleteMethod::Permanent;
        return plan;
    };
    std::optional<Clock::time_point> asked;
    size_t targets = 0;
    options.confirmDelete = [&](HWND, const DeletionSummary& summary) {
        asked = Clock::now();
        targets = summary.Count();
        return true;
    };
    Session session(options);
    MainWindow& window = session.Window();
    const auto wait = [&](const char* what, auto condition) {
        if (!session.Until(condition)) throw std::runtime_error(std::string("timed out: ") + what);
    };
    const std::string key = PathKey(record.path);
    wait("restored", [&] { return window.Folders().Count() == 1 && window.Records().Marks(key).size() == marked && window.Settled(); });
    session.Reset();
    window.OpenFolder(folder.Path().wstring());
    wait("first image", [&] { return session.ImageShown().has_value() && window.Settled(); });
    const StallWatch stall(window.Handle());
    std::vector<double> mark;
    for (int i = 0; i < 34; ++i) { // 1枚目の印を、交互に外して付ける。偶数回なので、元に戻る
        session.Reset();
        const auto begin = Clock::now();
        session.Key(VK_DELETE);
        wait("mark drawn", [&] { return session.ImageShown().has_value(); });
        if (i >= 4) mark.push_back(Ms(*session.ImageShown() - begin));
        if (window.State().Position().Index() == 0) continue;
        session.Reset(); // 付けると次の画像へ進むので、戻る
        session.Key(VK_LEFT);
        wait("back", [&] { return session.ImageShown().has_value() && window.Settled(); });
    }
    JudgeTimes("mark an image", mark, 100);
    Expect("marks are kept", window.Records().Marks(key).size() == marked);
    std::vector<double> rate;
    for (int i = 0; i < 36; ++i) { // 6回で一周する
        session.Reset();
        const auto begin = Clock::now();
        session.Key(VK_PRIOR);
        wait("rating drawn", [&] { return session.ImageShown().has_value(); });
        if (i >= 6) rate.push_back(Ms(*session.ImageShown() - begin));
    }
    JudgeTimes("rate while viewing", rate, 100);
    Expect("the rating is back to none", window.Records().Rating(key) == 0);

    const auto begin = Clock::now();
    PostMessageW(window.Handle(), WM_COMMAND, IDC_DELETE_MARKED, 0);
    wait("deletion", [&] { return window.Records().Marks(key).empty(); });
    printf("     asked after %.0f ms, deleted %zu images in %.0f ms\n", Ms(*asked - begin), marked, Ms(Clock::now() - *asked));
    wait("next page", [&] { return window.State().CurrentScreen() == Screen::Page && window.Settled(); });
    size_t files = 0;
    bool unmarked = true;
    for (const auto& entry : fs::directory_iterator(folder.Path())) {
        ++files;
        unmarked = unmarked && entry.path().filename().wstring().ends_with(L"0.jpg");
    }
    Expect("only marked images are deleted", targets == marked && files == left && unmarked && window.State().Position().Count() == left);
    Judge("longest UI stall", stall.Longest(), 50, "ms");
    Judge("peak memory without preloading", session.OtherPeakMb(), 300, "MB");
}

// Memory は、直接開かずに全体をメモリに読む。Copies は、読みながら複製し、2回目からは複製を開く(NAS と同じ経路。読む速さは内蔵ドライブのもの)
enum class PdfSourceKind { Direct, Memory, Copies };

// PDF を開き、先読みされたページと、まだのページへ移る。
void Pdf(const fs::path& folder, Size area, PdfSourceKind kind)
{
    const test::TempFolder data;
    const bool copies = kind == PdfSourceKind::Copies;
    MainWindow::Options options;
    if (copies) options.copies.folder = (data.Path() / L"copies").wstring();
    if (kind != PdfSourceKind::Direct)
        options.readFolder = [copies](const std::wstring& path, const std::stop_token& stop) {
            std::vector<PageInfo> pages = ReadFolder(path, stop);
            for (PageInfo& page : pages) page.direct = false, page.notDownloaded = copies; // 内蔵ドライブでも、複製の対象にする
            return pages;
        };
    Session session(options, area);
    const ViewerState& state = session.Window().State();
    std::vector<double> open, turn, jump, image;
    const StallWatch stall(session.Window().Handle());
    for (int i = 0; i < 33; ++i) {
        session.Reset();
        session.Clear();
        if (i > 0) session.Until([&] { return session.Painted().has_value(); }); // 一覧から外した後の描画は、開く時間に含めない
        const auto begin = Clock::now();
        if (!session.Open(folder) || state.CurrentScreen() != Screen::Page) {
            Expect("opens", false);
            return;
        }
        if (i >= 3) open.push_back(Ms(Clock::now() - begin)); // 最初の3回は、Windows の部品の読み込みを含む
        else printf("     open %d: %.1f ms\n", i + 1, Ms(Clock::now() - begin));
        if (copies) Expect("PDF is copied", session.Until([&] { return session.Window().Copies()->Idle() && session.Window().Copies()->Count() > 0; }));
        session.Reset();
        const auto end = Clock::now();
        session.Key(VK_END); // まだ描いていない
        session.Until([&] { return session.Painted().has_value(); });
        jump.push_back(Ms(*session.Painted() - end));
        session.Until([&] { return session.ImageShown().has_value() && state.CurrentScreen() == Screen::Page; });
        image.push_back(Ms(Clock::now() - end));
    }
    session.Until([&] { return session.Window().Preload().Idle(); });
    session.Key(VK_HOME);
    session.Settle();
    session.Until([&] { return session.Window().Preload().Idle(); });
    const size_t count = state.Position().Count();
    printf("     %zu pages, preloaded %.0f MB\n", count, static_cast<double>(session.Window().Preload().UsedBytes()) / (1 << 20));
    for (int i = 0; i < 60; ++i) {
        const bool forward = state.Position().Index() < std::min<size_t>(count - 1, 20) && (i / 20) % 2 == 0;
        session.Until([&] { return session.Window().Preload().Idle(); });
        session.Reset();
        const auto begin = Clock::now();
        session.Key(forward || state.Position().Index() == 0 ? VK_RIGHT : VK_LEFT);
        session.Until([&] { return session.ImageShown().has_value(); });
        turn.push_back(Ms(*session.ImageShown() - begin));
    }
    JudgeTimes("open to first page", open, 300);
    JudgeTimes("jump to an undrawn page, first paint", jump, 100);
    printf("     jump to image: median %.1f p95 %.1f ms\n", Percentile(image, 50), Percentile(image, 95));
    JudgeTimes("turn to a preloaded page", turn, 100);
    Judge("longest UI stall", stall.Longest(), 50, "ms");
    Judge("peak memory without preloading", session.OtherPeakMb(), 300, "MB");
}

// ページ数とサイズの大きい PDF。1ページにつき 500KB の、意味のないデータを足す
void LargePdf(int pages, bool copies)
{
    const test::TempFolder folder;
    folder.Write(L"1.pdf", test::MakePdf({pages, false, 500000}));
    if (copies) return Pdf(folder.Path(), {1920, 1080}, PdfSourceKind::Copies);
    Pdf(folder.Path(), {1920, 1080}, PdfSourceKind::Direct);
    LowMemory(folder.Path(), 450);
}

void ManyFolders(const fs::path& work, int count)
{
    const fs::path parent = work / (L"folders" + std::to_wstring(count));
    for (int i = 1; i <= count; ++i) MakeFolder(parent / std::to_wstring(i), 3);
    Folders(Subfolders(parent, static_cast<size_t>(count)));
}

void Large(const fs::path& work, int count)
{
    printf("--- %d images\n", count);
    const fs::path folder = work / std::to_wstring(count);
    MakeFolder(folder, count);
    {
        Session session;
        const StallWatch stall(session.Window().Handle());
        const auto begin = Clock::now();
        Expect("opens", session.Open(folder));
        printf("     open to first image: %.0f ms\n", Ms(Clock::now() - begin));
        const Navigator& position = session.Window().State().Position();
        Expect("page count is correct", position.Count() == static_cast<size_t>(count));
        Expect("first page is 1.jpg", session.Window().State().PageName() == "1.jpg");
        session.Reset();
        session.Key(VK_END);
        Expect("last page is shown", session.Until([&] { return session.ImageShown().has_value(); }) &&
                                         session.Window().State().PageName() == std::to_string(count) + ".jpg");
        Judge("longest UI stall", stall.Longest(), 50, "ms");
        printf("     private %.1f MB\n", PrivateMb());
    }
    auto session = std::make_unique<Session>();
    session->Window().OpenFolder(folder.wstring());
    const auto begin = Clock::now();
    session.reset();
    Judge("close while opening", Ms(Clock::now() - begin), 1000, "ms");
}

void HugeImages(const fs::path& work)
{
    puts("--- huge images (12000x9000)");
    const fs::path folder = work / L"huge";
    if (!fs::exists(folder / L"2.png")) {
        fs::create_directories(folder);
        const auto write = [&folder](const wchar_t* name, const GUID& container) {
            const auto data = test::MakeSample(container, 12000, 9000);
            std::ofstream(folder / name, std::ios::binary)
                .write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        };
        write(L"1.jpg", GUID_ContainerFormatJpeg);
        write(L"2.png", GUID_ContainerFormatPng);
    }
    Session session;
    const StallWatch stall(session.Window().Handle());
    const auto begin = Clock::now();
    Expect("JPEG is shown", session.Open(folder) && session.ImageShown());
    printf("     JPEG: %.0f ms\n", Ms(Clock::now() - begin));
    session.Reset();
    const auto next = Clock::now();
    session.Key(VK_RIGHT);
    Expect("PNG is shown", session.Until([&] { return session.ImageShown().has_value(); }));
    printf("     PNG: %.0f ms\n", Ms(Clock::now() - next));
    Judge("longest UI stall", stall.Longest(), 50, "ms");
}

// Job Object でメモリの上限を下げ、先読みの上限に届く前に確保が失敗するようにする。
void LowMemory(const fs::path& folder, size_t limitMb)
{
    printf("     process limit %zu MB\n", limitMb);
    const UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    if (!AssignProcessToJobObject(job.Get(), GetCurrentProcess())) {
        Expect("job object is available", false);
        return;
    }
    const auto limit = [&job](size_t bytes) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        if (bytes) info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        info.ProcessMemoryLimit = bytes;
        return SetInformationJobObject(job.Get(), JobObjectExtendedLimitInformation, &info, sizeof info) != FALSE;
    };
    constexpr Size kArea{1920, 1080};
    Session session({2048ull << 20, std::chrono::seconds(2)}, kArea);
    const uint64_t normal = session.Window().MemoryLimit();
    uint64_t lowest = normal;
    const ViewerState& state = session.Window().State();
    Expect("limit is applied", limit(limitMb << 20));
    {
        const StallWatch stall(session.Window().Handle());
        Expect("opens", session.Open(folder));
        for (const WPARAM key : {VK_RIGHT, VK_LEFT, VK_RIGHT}) {
            const size_t end = key == VK_RIGHT ? 120 : 0;
            const KeyRepeat keys(session.Window().View().Handle(), key, 120);
            Expect("keeps moving", session.Until([&] {
                lowest = std::min(lowest, session.Window().MemoryLimit());
                return state.Position().Index() == end;
            }, std::chrono::seconds(20)));
        }
        Expect("current page is shown", session.Settle() && state.CurrentScreen() == Screen::Page);
        Judge("longest UI stall", stall.Longest(), 50, "ms");
    }
    printf("     preload limit went down to %llu of %llu MB\n", lowest >> 20, normal >> 20);
    Expect("the limit was reached", lowest < normal);
    Expect("limit is removed", limit(0));
    Expect("preload limit is restored", session.Until([&] { return session.Window().MemoryLimit() == normal; }, std::chrono::seconds(20)));
    Expect("full quality is shown again", session.Until([&] {
        const auto picture = session.Window().FindImage(state.Position().Index());
        return picture && picture->size == Fit(picture->sourceSize, kArea) && session.Window().Preload().Idle();
    }, std::chrono::seconds(20)));
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        test::Ok(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
        const INITCOMMONCONTROLSEX controls{sizeof controls, ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        const std::wstring command = argc >= 3 ? argv[1] : L"";
        if (command == L"startup") Startup(argv[2], argc >= 5 ? Subfolders(argv[3], static_cast<size_t>(_wtoi(argv[4]))) : std::vector<std::wstring>{},
                                                argc == 6 && std::wstring_view(argv[5]) == L"copies", argc == 6 && std::wstring_view(argv[5]) == L"records");
        else if (command == L"copies") Copies(argv[2]);
        else if (command == L"cleanup") Cleanup(_wtoi(argv[2]));
        else if (command == L"clearcopies" && argc == 4) ClearCopies(_wtoi(argv[2]), argv[3]);
        else if (command == L"settings") SettingsScreen(argv[2], argc == 4 && std::wstring_view(argv[3]) == L"copies");
        else if (command == L"movecopies") MoveCopies(_wtoi(argv[2]));
        else if (command == L"folders" && argc == 4) Folders(Subfolders(argv[2], static_cast<size_t>(_wtoi(argv[3]))));
        else if (command == L"edge" && argc == 4) UnregisterEdge(Subfolders(argv[2], static_cast<size_t>(_wtoi(argv[3]))));
        else if (command == L"clearmarks") ClearMarks(static_cast<size_t>(_wtoi(argv[2])));
        else if (command == L"remove" && argc == 5) RemoveMany(Subfolders(argv[2], static_cast<size_t>(_wtoi(argv[3]))), static_cast<size_t>(_wtoi(argv[4])));
        else if (command == L"sort" && argc == 4) Sort(Subfolders(argv[2], static_cast<size_t>(_wtoi(argv[3]))));
        else if (command == L"history" && argc == 5) HistoryScreen(Subfolders(argv[2], static_cast<size_t>(_wtoi(argv[3]))), static_cast<size_t>(_wtoi(argv[4])));
        else if (command == L"manyfolders" && argc == 4) ManyFolders(argv[2], _wtoi(argv[3]));
        else if (command == L"reload" && argc == 4) Reload(argv[2], static_cast<size_t>(_wtoi(argv[3])));
        else if (command == L"flip") Flip(argv[2]);
        else if (command == L"cycles") Cycles(argv[2], argc > 3 ? std::max(50, _wtoi(argv[3])) : 100);
        else if (command == L"pdf" && argc >= 5) Pdf(argv[2], {static_cast<uint32_t>(_wtoi(argv[3])), static_cast<uint32_t>(_wtoi(argv[4]))},
                                                  argc <= 5 ? PdfSourceKind::Direct : std::wstring_view(argv[5]) == L"copies" ? PdfSourceKind::Copies : PdfSourceKind::Memory);
        else if (command == L"largepdf") LargePdf(_wtoi(argv[2]), argc > 3);
        else if (command == L"large" && argc == 4) Large(argv[2], _wtoi(argv[3]));
        else if (command == L"delete") DeleteImages(_wtoi(argv[2]));
    else if (command == L"huge") HugeImages(argv[2]);
        else if (command == L"memory" && argc == 4) LowMemory(argv[2], _wtoi(argv[3]));
        else if (command == L"zoom") ZoomAndJump(argv[2], {1920, 1080});
        else if (command == L"stretch" && argc == 4) Stretch({static_cast<uint32_t>(_wtoi(argv[2])), static_cast<uint32_t>(_wtoi(argv[3]))});
        else if (command == L"hold" && argc >= 6)
            Hold(argv[2], {static_cast<uint32_t>(_wtoi(argv[3])), static_cast<uint32_t>(_wtoi(argv[4]))}, _wtoi(argv[5]),
                 argc > 6 ? _wtoi(argv[6]) : 0);
        else {
            fputs("usage: perf startup <exe> [<parent folder> <folders> [copies|records]] | sort <parent folder> <folders> | copies <folder> | cleanup <count> | clearcopies <count> <folder> | settings <exe> [copies] | folders <parent folder> <folders> | manyfolders <work folder> <folders> | reload <parent folder> <folders> | flip <folder> | cycles <folder> | large <work folder> <count> | huge <work folder>\n"
                  "       hold <folder> <width> <height> <limit MB, 0 = default> [decode threads] | zoom <folder> | delete <images> | clearmarks <folders> | stretch <width> <height> | memory <folder> <process MB>\n", stderr);
            return 2;
        }
    } catch (const std::exception& e) {
        printf("FAIL %s\n", e.what());
        return 1;
    }
    printf("%d item(s) missed\n", missed);
    EndProcessAfterPdf(missed ? 1 : 0); // stdout はためずに書いている
    return missed ? 1 : 0;
}
