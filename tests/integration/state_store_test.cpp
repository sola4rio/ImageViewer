#include "platform/state_store.h"
#include "platform/text_file.h"
#include "platform/handles.h"
#include "temp_folder.h"
#include "test.h"
#include "wait_until.h"

#include <fstream>
#include <iterator>

using namespace iv;
using namespace iv::test;
using namespace std::chrono_literals;

namespace {

const SavedState kState{{{"C:\\a", "1.jpg"}, {"C:\\日本語", ""}}, 1};
const auto kIgnore = [] {};
constexpr auto kRetry = 60s, kExit = 10s; // 書き終えてから閉じる。CI のディスクは、アプリの上限(800ms)より遅くなることがある

std::string ReadText(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

void WriteText(const std::filesystem::path& path, std::string_view text)
{
    std::ofstream(path, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
}

SavedState Load(const std::filesystem::path& folder)
{
    StateStore store(folder.wstring(), kIgnore);
    std::optional<SavedState> loaded;
    CHECK(WaitUntil([&] { return (loaded = store.TakeLoaded()).has_value(); }));
    return loaded.value_or(SavedState{});
}

} // namespace

TEST(StateIsSavedAndRestored)
{
    const TempFolder temp;
    const auto folder = temp.Path() / L"new" / L"ImageViewer"; // なければ作る
    CHECK(Load(folder) == SavedState{});
    {
        StateStore store(folder.wstring(), kIgnore, kRetry, kExit);
        store.Save({});
        store.Save(kState); // 終了時に、最後の内容を書き終える
    }
    CHECK(Load(folder) == kState);
    CHECK(!std::filesystem::exists(folder / L"folders.txt.tmp"));
}

TEST(DamagedFileIsKeptAside)
{
    const TempFolder temp;
    const std::string broken = FormatState(kState).substr(0, 30);
    WriteText(temp.Path() / L"folders.txt", broken);
    CHECK(Load(temp.Path()) == SavedState{});
    CHECK_EQ(ReadText(temp.Path() / L"folders.damaged.txt"), broken);
}

TEST(InterruptedSaveKeepsPreviousState)
{
    // 書込途中で強制終了すると、一時ファイルだけが途切れて残る
    const TempFolder temp;
    WriteText(temp.Path() / L"folders.txt", FormatState(kState));
    WriteText(temp.Path() / L"folders.txt.tmp", "ImageViewer-st");
    CHECK(Load(temp.Path()) == kState);
    { StateStore(temp.Path().wstring(), kIgnore, kRetry, kExit).Save({{{"C:\\b", ""}}, 0}); }
    CHECK_EQ(Load(temp.Path()).folders.size(), 1u);
}

TEST(NewerFileIsNotOverwritten)
{
    const TempFolder temp;
    std::string text = FormatState(kState);
    text.replace(text.find(" 1\n"), 3, " 9\n");
    WriteText(temp.Path() / L"folders.txt", text);
    CHECK(Load(temp.Path()) == SavedState{});
    { StateStore(temp.Path().wstring(), kIgnore, kRetry, kExit).Save(kState); }
    CHECK_EQ(ReadText(temp.Path() / L"folders.txt"), text);
}

TEST(FailedSaveIsRetried)
{
    const TempFolder temp;
    const auto file = temp.Path() / L"folders.txt";
    const std::string before = FormatState({{{"C:\\old", ""}}, 0});
    WriteText(file, before);
    StateStore store(temp.Path().wstring(), kIgnore, 20ms);
    CHECK(WaitUntil([&] { return store.TakeLoaded().has_value(); }));
    {
        // ほかのアプリが開いていて、置き換えられない
        const UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(static_cast<bool>(lock));
        store.Save(kState);
        CHECK(WaitUntil([&] { return store.Failing(); }));
        CHECK_EQ(ReadText(file), before);
    }
    CHECK(WaitUntil([&] { return !store.Failing() && ReadText(file) == FormatState(kState); }));
}

TEST(UnreadableFileIsNotOverwritten)
{
    const TempFolder temp;
    const auto file = temp.Path() / L"folders.txt";
    WriteText(file, FormatState(kState));
    {
        const UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(Load(temp.Path()) == SavedState{});
        StateStore(temp.Path().wstring(), kIgnore, kRetry, kExit).Save({});
    }
    CHECK(Load(temp.Path()) == kState);
}

TEST(FlushTriesAgainWithoutWaiting)
{
    const TempFolder temp;
    const auto file = temp.Path() / L"folders.txt";
    WriteText(file, FormatState({}));
    StateStore store(temp.Path().wstring(), kIgnore, std::chrono::hours(1));
    CHECK(WaitUntil([&] { return store.TakeLoaded().has_value(); }));
    CHECK(store.Flush(10s)); // 待っている保存がない
    {
        const UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(static_cast<bool>(lock));
        store.Save(kState);
        CHECK(!store.Flush(10s) && store.Failing());
        CHECK(!store.Flush(10s));
    }
    CHECK(store.Flush(10s) && !store.Failing());
    CHECK_EQ(ReadText(file), FormatState(kState));
}

TEST(SettingsAreSavedSeparately)
{
    const TempFolder temp;
    const Settings settings{1024, false, "D:\\複製", 10, 30, true, {"C:\\前"}};
    { StateStore(temp.Path().wstring(), kIgnore, kRetry, kExit).SaveSettings(settings); }
    CHECK(!std::filesystem::exists(temp.Path() / L"folders.txt"));
    WriteText(temp.Path() / L"folders.txt", "broken"); // 片方が壊れていても、もう片方は使う
    {
        StateStore store(temp.Path().wstring(), kIgnore);
        std::optional<SavedState> state;
        CHECK(WaitUntil([&] { return (state = store.TakeLoaded()).has_value(); }));
        CHECK(state == SavedState{} && store.TakeSettings() == settings && !store.TakeSettings());
        store.Save(kState);
    }
    CHECK(Load(temp.Path()) == kState && ParseSettings(ReadText(temp.Path() / L"settings.txt")).settings == settings);

    WriteText(temp.Path() / L"settings.txt", "broken");
    CHECK(Load(temp.Path()) == kState);
    CHECK_EQ(ReadText(temp.Path() / L"settings.damaged.txt"), "broken");
}

TEST(FailedSettingsDoNotBlockFolderList)
{
    const TempFolder temp;
    const auto file = temp.Path() / L"settings.txt";
    const std::string before = FormatSettings({});
    WriteText(file, before);
    StateStore store(temp.Path().wstring(), kIgnore, 20ms);
    CHECK(WaitUntil([&] { return store.TakeSettings().has_value(); }));
    {
        const UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        store.SaveSettings(Settings{1024});
        store.Save(kState);
        CHECK(WaitUntil([&] { return store.SettingsFailing() && ReadText(temp.Path() / L"folders.txt") == FormatState(kState); }));
        CHECK(!store.StateFailing() && store.Failing() && !store.Flush(200ms) && ReadText(file) == before);
    }
    CHECK(WaitUntil([&] { return !store.Failing(); }));
    CHECK(ParseSettings(ReadText(file)).settings.memoryMb == 1024);
}

namespace {

const std::vector<FolderRecord> kRecords{{"C:\\a", 100, "1.jpg"}, {"C:\\日本語", 200, "2.jpg"}};

std::vector<FolderRecord> LoadRecords(const std::filesystem::path& folder)
{
    StateStore store(folder.wstring(), kIgnore);
    std::optional<std::vector<FolderRecord>> loaded;
    CHECK(WaitUntil([&] { return (loaded = store.TakeRecords()).has_value(); }));
    return loaded.value_or(std::vector<FolderRecord>{});
}

} // namespace

TEST(RecordsAreSavedSeparately)
{
    const TempFolder temp;
    { StateStore(temp.Path().wstring(), kIgnore, kRetry, kExit).SaveRecords(kRecords); }
    CHECK(!std::filesystem::exists(temp.Path() / L"folders.txt"));
    WriteText(temp.Path() / L"folders.txt", "broken");
    CHECK(LoadRecords(temp.Path()) == kRecords);
}

TEST(DamagedRecordsKeepReadablePart)
{
    const TempFolder temp;
    const std::string text = FormatRecords(kRecords), broken = text.substr(0, text.find("C:\\\\日本語"));
    WriteText(temp.Path() / L"records.txt", broken);
    WriteText(temp.Path() / L"folders.txt", FormatState(kState));
    CHECK(LoadRecords(temp.Path()) == std::vector<FolderRecord>{kRecords[0]});
    CHECK_EQ(ReadText(temp.Path() / L"records.damaged.txt"), broken);
    CHECK(ParseRecords(ReadText(temp.Path() / L"records.txt")).status == StateStatus::Ok); // 読めた分は、すぐに書き直す
    CHECK(Load(temp.Path()) == kState);
}

TEST(FailedRecordsDoNotBlockFolderList)
{
    const TempFolder temp;
    const auto file = temp.Path() / L"records.txt";
    WriteText(file, FormatRecords({}));
    StateStore store(temp.Path().wstring(), kIgnore, 20ms);
    CHECK(WaitUntil([&] { return store.TakeRecords().has_value(); }));
    {
        const UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        store.SaveRecords(kRecords);
        store.Save(kState);
        CHECK(WaitUntil([&] { return store.RecordsFailing() && ReadText(temp.Path() / L"folders.txt") == FormatState(kState); }));
        CHECK(!store.StateFailing() && store.Failing() && !store.Flush(200ms));
    }
    CHECK(WaitUntil([&] { return !store.Failing(); }));
    CHECK_EQ(ReadText(file), FormatRecords(kRecords));
}

TEST(DamagedRecordsCopyIsRemoved)
{
    const TempFolder temp;
    const auto file = temp.Path() / L"records.damaged.txt";
    WriteText(file, "before");
    WriteText(temp.Path() / L"folders.damaged.txt", "keep");
    StateStore store(temp.Path().wstring(), kIgnore, 20ms, kExit);
    CHECK(WaitUntil([&] { return store.TakeLoaded().has_value(); }));
    {
        const UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        CHECK(static_cast<bool>(lock));
        store.RemoveDamagedRecords();
        store.SaveRecords(kRecords); // 消せなくても、保存は妨げない
        CHECK(WaitUntil([&] { return ReadText(temp.Path() / L"records.txt") == FormatRecords(kRecords); }));
        CHECK(!store.Failing() && std::filesystem::exists(file));
    }
    CHECK(WaitUntil([&] { return !std::filesystem::exists(file); }));
    store.RemoveDamagedRecords(); // もうない
    CHECK(store.Flush(5s));
    CHECK_EQ(ReadText(temp.Path() / L"folders.damaged.txt"), "keep");
}

TEST(ExportKeepsPreviousFileOnFailure)
{
    const TempFolder temp;
    const auto file = temp.Path() / L"評価.csv";
    const auto files = [&] { return std::distance(std::filesystem::directory_iterator(temp.Path()), std::filesystem::directory_iterator()); };
    WriteText(temp.Path() / L"評価.csv.tmp", "利用者のファイル"); // 名前が似ていても、触れない
    CHECK_EQ(ExportTextFile(file.wstring(), "1"), DWORD{ERROR_SUCCESS});
    CHECK_EQ(ReadText(file), "1");
    CHECK_EQ(ExportTextFile(file.wstring(), "2"), DWORD{ERROR_SUCCESS});
    CHECK(ReadText(file) == "2" && files() == 2);
    {
        const UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)); // Excel で開いている
        CHECK(static_cast<bool>(lock));
        CHECK(ExportTextFile(file.wstring(), "3") != ERROR_SUCCESS);
    }
    std::stop_source stop;
    stop.request_stop();
    CHECK_EQ(ExportTextFile(file.wstring(), "4", stop.get_token()), DWORD{ERROR_CANCELLED});
    CHECK(ReadText(file) == "2" && files() == 2); // 一時ファイルを残さない
    CHECK(ExportTextFile((temp.Path() / L"ない" / L"a.csv").wstring(), "5") != ERROR_SUCCESS);
    CHECK_EQ(ReadText(temp.Path() / L"評価.csv.tmp"), "利用者のファイル");
}
