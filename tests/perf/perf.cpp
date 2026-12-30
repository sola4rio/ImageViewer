// 応答、メモリ、大量データの計測。scripts/perf.ps1 と scripts/stress.ps1 から使う。
#include "platform/handles.h"
#include "sample_image.h"
#include "ui/main_window.h"

#include <windows.h>

#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace iv;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock; // QueryPerformanceCounter を使っている

namespace {

int missed = 0;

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
    Session()
    {
        window_.View().SetPaintObserver([this](bool image) {
            const auto now = Clock::now();
            if (!painted_) painted_ = now;
            if (image && !image_) image_ = now;
        });
        ShowWindow(window_.Handle(), SW_SHOWNOACTIVATE);
        Until([this] { return painted_.has_value(); });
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
            MSG message;
            if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
                continue;
            }
            if (window_.PreTranslate(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return true;
    }

    bool Open(const fs::path& folder)
    {
        Reset();
        window_.OpenFolder(folder.wstring());
        return Until([this] { return image_ || window_.State().CurrentScreen() == Screen::Error; });
    }
    void Key(WPARAM key) { PostMessageW(window_.View().Handle(), WM_KEYDOWN, key, 1); }
    bool Settle()
    {
        return Until([this] { return window_.State().CurrentScreen() != Screen::Loading; });
    }

private:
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

void Startup(const std::wstring& exe)
{
    std::vector<double> times, memory;
    for (int i = 0; i < 33; ++i) {
        STARTUPINFOW startup{sizeof startup};
        PROCESS_INFORMATION info{};
        std::wstring command = L"\"" + exe + L"\"";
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
        const HWND view = FindWindowExW(window, nullptr, L"ImageViewerView", nullptr);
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
    Judge("private bytes after startup", Percentile(memory, 100), 50, "MB");
}

void Flip(const fs::path& folder)
{
    Session session;
    Expect("folder opens", session.Open(folder));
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
    printf("     key to image: median %.1f p95 %.1f max %.1f ms (no target until preloading)\n", Percentile(image, 50),
           Percentile(image, 95), Percentile(image, 100));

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
        const auto begin = Clock::now();
        session.Open(folder);
        open.push_back(Ms(Clock::now() - begin));
    }
    JudgeTimes("open 500-image folder to first image", open, 300);
    Judge("longest UI stall", stall.Longest(), 50, "ms");
    Judge("peak private bytes", static_cast<double>(Memory().PeakPagefileUsage) / (1 << 20), 300, "MB");
}

void Cycles(const fs::path& folder)
{
    struct Sample { double mb; DWORD gdi, user, handles; };
    std::vector<Sample> samples;
    for (int i = 1; i <= 100; ++i) {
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
    // 揺れを除くため、10〜30 回目と 80〜100 回目の中央値を比べる。
    const auto growth = [&samples](auto field) {
        const auto median = [&](size_t from, size_t to) {
            std::vector<double> values;
            for (size_t i = from; i < to; ++i) values.push_back(static_cast<double>(samples[i].*field));
            return Percentile(values, 50);
        };
        return median(80, 100) - median(10, 30);
    };
    Judge("private bytes growth over 70 cycles", growth(&Sample::mb), 5, "MB");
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

// Job Object でメモリの上限を下げ、足りない間も動き続け、戻したら表示できることを確かめる。
void LowMemory(const fs::path& work)
{
    puts("--- low memory");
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
    Session session;
    Expect("opens", session.Open(work / L"huge"));
    session.Key(VK_RIGHT);
    session.Settle();
    int errors = 0;
    {
        const StallWatch stall(session.Window().Handle());
        Expect("limit is applied", limit(Memory().PrivateUsage + (4 << 20)));
        for (int i = 0; i < 20; ++i) {
            session.Key(i % 2 ? VK_RIGHT : VK_LEFT);
            session.Until([&] { return session.Window().State().CurrentScreen() == Screen::Loading; }, std::chrono::seconds(2));
            Expect("still responds", session.Settle());
            errors += session.Window().State().CurrentScreen() == Screen::Error;
        }
        printf("     errors shown while limited: %d of 20, longest UI stall %.0f ms\n", errors, stall.Longest());
        Expect("the limit was reached", errors > 0);
    }
    Expect("limit is removed", limit(0));
    session.Reset();
    session.Key(session.Window().State().Position().CanMoveBack() ? VK_LEFT : VK_RIGHT);
    Expect("image is shown again", session.Until([&] { return session.ImageShown().has_value(); }));
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        test::Ok(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
        const INITCOMMONCONTROLSEX controls{sizeof controls, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&controls);
        const std::wstring command = argc >= 3 ? argv[1] : L"";
        if (command == L"startup") Startup(argv[2]);
        else if (command == L"flip") Flip(argv[2]);
        else if (command == L"cycles") Cycles(argv[2]);
        else if (command == L"large" && argc == 4) Large(argv[2], _wtoi(argv[3]));
        else if (command == L"huge") {
            HugeImages(argv[2]);
            LowMemory(argv[2]);
        } else {
            fputs("usage: perf startup <exe> | flip <folder> | cycles <folder> | large <work folder> <count> | huge <work folder>\n", stderr);
            return 2;
        }
    } catch (const std::exception& e) {
        printf("FAIL %s\n", e.what());
        return 1;
    }
    printf("%d item(s) missed\n", missed);
    return missed ? 1 : 0;
}
