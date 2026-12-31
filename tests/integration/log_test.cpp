#include "platform/handles.h"
#include "platform/log.h"
#include "platform/win_error.h"
#include "temp_folder.h"
#include "test.h"
#include "wait_until.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <thread>

using namespace iv;
using namespace iv::test;
using namespace std::chrono_literals;

namespace {

namespace fs = std::filesystem;

std::vector<fs::path> Logs(const fs::path& folder)
{
    std::vector<fs::path> files;
    if (fs::exists(folder))
        for (const auto& entry : fs::directory_iterator(folder))
            if (entry.path().extension() == L".log") files.push_back(entry.path());
    std::ranges::sort(files);
    return files;
}

// 共有を許して読む
std::string Text(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

// line を書き終えたか。Log は終了のときに0.5秒しか待たないので、すべて書けたことを確かめるテストでは、閉じる前に待つ
bool Written(const fs::path& folder, const std::string& line)
{
    return std::ranges::any_of(Logs(folder), [&](const fs::path& path) {
        // 読んでいる間も、古いログを消せるように開く
        const UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
        std::string text(10000, '\0');
        DWORD bytes = 0;
        if (!file || !ReadFile(file.Get(), text.data(), static_cast<DWORD>(text.size()), &bytes, nullptr)) return false;
        return std::string_view(text.data(), bytes).ends_with(line);
    });
}

size_t CountOf(std::string_view text, std::string_view part)
{
    size_t count = 0;
    for (size_t at = 0; (at = text.find(part, at)) != std::string_view::npos; at += part.size()) ++count;
    return count;
}

Log::Options OptionsFor(const fs::path& folder, Log::Limits limits = {})
{
    Log::Options options;
    options.folder = folder.wstring();
    options.header = "header";
    options.limits = [limits] { return limits; };
    return options;
}

} // namespace

TEST(FailuresAreLoggedWithPath)
{
    const TempFolder temp;
    const fs::path folder = temp.Path() / L"new" / L"logs"; // なければ作る
    LogEvent("before"); // 受け取る先がなければ、何もしない
    {
        const Log log(OptionsFor(folder));
        LogEvent("started");
        LogFailure("CreateFileW", ERROR_BAD_NETPATH, L"\\\\nas\\写真\\1.jpg");
        std::thread([] { LogFailure("ReadFile", ERROR_SEM_TIMEOUT); }).join();
        CHECK(WaitUntil([&] { return Logs(folder).size() == 1 && Text(Logs(folder)[0]).find("ReadFile") != std::string::npos; })); // 終了を待たずに書く
        LogEvent("last");
    }
    LogEvent("after");
    CHECK_EQ(Logs(folder).size(), 1u);
    const std::string text = Text(Logs(folder)[0]);
    CHECK(text.find("] header\n") < text.find("] started\n"));
    CHECK(text.find("failure: CreateFileW: 53 (0x00000035) \\\\nas\\写真\\1.jpg\n") != std::string::npos);
    CHECK(text.ends_with("] last\n") && CountOf(text, "\n") == 5 && text.find("before") == std::string::npos);
}

TEST(EachStartMakesNewLogAndRemovesOldOnes)
{
    const TempFolder temp;
    std::ofstream(temp.Path() / L"ImageViewer-memo.log") << "x"; // 利用者のファイル
    std::ofstream(temp.Path() / L"ImageViewer-20200101-000000-001.log") << "oldest";
    for (int i = 0; i < 5; ++i) {
        const Log log(OptionsFor(temp.Path(), {10 << 20, 3}));
        LogEvent("start " + std::to_string(i));
        CHECK(WaitUntil([&] { return Written(temp.Path(), "start " + std::to_string(i) + "\n"); }));
    }
    const std::vector<fs::path> files = Logs(temp.Path());
    CHECK_EQ(files.size(), 4u);
    CHECK(fs::exists(temp.Path() / L"ImageViewer-memo.log") && !fs::exists(temp.Path() / L"ImageViewer-20200101-000000-001.log"));
    CHECK(Text(files[0]).find("start 2") != std::string::npos && Text(files[2]).find("start 4") != std::string::npos);
}

TEST(FullLogContinuesInNextFile)
{
    const TempFolder temp;
    {
        const Log log(OptionsFor(temp.Path(), {2000, 4}));
        for (int i = 0; i < 1000; ++i) LogEvent("entry " + std::to_string(i));
        CHECK(WaitUntil([&] { return Written(temp.Path(), "entry 999\n"); }));
    }
    const std::vector<fs::path> files = Logs(temp.Path());
    CHECK_EQ(files.size(), 4u);
    for (const fs::path& file : files) CHECK(fs::file_size(file) <= 2000 && Text(file).find("] header\n") != std::string::npos);
    CHECK(Text(files.back()).ends_with("entry 999\n"));
}

TEST(RepeatedEntriesAreCounted)
{
    const TempFolder temp;
    Log::Options options = OptionsFor(temp.Path());
    options.repeatInterval = 50ms;
    {
        const Log log(options);
        for (int i = 0; i < 1000; ++i) LogFailure("CreateFileW", 5);
        CHECK(WaitUntil([&] { return !Logs(temp.Path()).empty() && Text(Logs(temp.Path())[0]).find("(repeated ") != std::string::npos; })); // 別の内容が来なくても書く
        LogEvent("other");
        LogEvent("other");
    }
    const std::string text = Text(Logs(temp.Path())[0]);
    CHECK_EQ(CountOf(text, "failure: CreateFileW: 5 "), 1u);
    size_t repeats = 0;
    for (size_t at = 0; (at = text.find("(repeated ", at)) != std::string::npos; ++at) repeats += std::stoul(text.substr(at + 10));
    CHECK_EQ(repeats, 1000u); // 999 と、other の1件
    CHECK(text.ends_with("(repeated 1 more times)\n"));
}

TEST(UnwritableLogIsGivenUp)
{
    const TempFolder temp;
    std::ofstream(temp.Path() / L"file") << "x";
    const auto begin = std::chrono::steady_clock::now();
    {
        const Log log(OptionsFor(temp.Path() / L"file" / L"logs")); // フォルダーを作れない
        for (int i = 0; i < 1000; ++i) LogEvent("entry " + std::to_string(i));
    }
    CHECK(std::chrono::steady_clock::now() - begin < 1s);
    const Log log(OptionsFor(temp.Path() / L"logs")); // 次の起動では、また試す
    LogEvent("works");
    CHECK(WaitUntil([&] { return Logs(temp.Path() / L"logs").size() == 1; }));
}

TEST(SlowLogDoesNotBlockOrGrow)
{
    const TempFolder temp;
    Log::Options options = OptionsFor(temp.Path());
    options.maxQueuedBytes = 1000;
    const UniqueHandle ready(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    options.limits = [&] { return WaitForSingleObject(ready.Get(), 10000), Log::Limits{}; }; // 書き始められない間
    {
        const Log log(options);
        std::vector<std::jthread> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([t] {
                for (int i = 0; i < 1000; ++i) LogEvent(std::to_string(t) + " entry " + std::to_string(i));
            });
        threads.clear();
        SetEvent(ready.Get());
        CHECK(WaitUntil([&] { return !Logs(temp.Path()).empty() && Text(Logs(temp.Path())[0]).find(" entries were dropped") != std::string::npos; }));
    }
    const std::string text = Text(Logs(temp.Path())[0]);
    const size_t at = text.find(" entries were dropped"), start = text.rfind(' ', at - 1) + 1;
    CHECK_EQ(CountOf(text, " entry ") + std::stoul(text.substr(start, at - start)), 4000u);
}
