#include "core/utf8.h"
#include "core/folder_diff.h"
#include "platform/folder_reader.h"
#include "platform/natural_order.h"
#include "platform/win_error.h"
#include "temp_folder.h"
#include "test.h"

#include <sddl.h>

#include <algorithm>

using namespace iv;
using iv::test::TempFolder;

namespace {

LoadError ReasonFor(const std::wstring& path)
{
    try {
        ReadFolder(path, {});
        return LoadError::None;
    } catch (const LoadFailure& e) {
        return e.Reason();
    }
}

bool SetAccess(const std::wstring& path, const wchar_t* sddl)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr)) return false;
    const bool ok = SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, descriptor) != FALSE;
    LocalFree(descriptor);
    return ok;
}

std::vector<std::string> Names(const std::wstring& path)
{
    std::vector<std::string> names;
    for (const PageInfo& page : ReadFolder(path, {})) names.push_back(page.name);
    return names;
}

} // namespace

TEST(NaturalOrderMatchesExplorer)
{
    // エクスプローラーで確かめられる順。数字は大きさ、漢字は読みに近い順、ハイフンはほぼ無視
    const std::vector<std::wstring> expected{L"1.jpg", L"2.jpg", L"10.jpg", L"a.jpg", L"a01.jpg", L"a1.jpg", L"a-1.jpg",
                                             L"a2.jpg", L"a10.jpg", L"亜.jpg", L"愛.jpg", L"一.jpg", L"山.jpg", L"川.jpg",
                                             L"第1話.jpg", L"第2話.jpg", L"第１０話.jpg"};
    for (size_t i = 0; i < expected.size(); ++i)
        for (size_t k = 0; k < expected.size(); ++k) {
            const int order = CompareNatural(ToUtf8(expected[i]), ToUtf8(expected[k]));
            CHECK_EQ((order > 0) - (order < 0), (i > k) - (i < k));
        }
}

TEST(ReadFolderListsImagesInOrder)
{
    const TempFolder folder;
    for (const wchar_t* name : {L"10.jpg", L"2.JPG", L"1.png", L"表紙.gif", L"memo.txt", L"doc.pdf"}) folder.Write(name);
    std::filesystem::create_directory(folder.Path() / L"sub.jpg");
    // 開けない PDF も、1ページ分のエラーとして並べる(docs/behavior.md 2.1)
    const std::vector<std::string> expected{"1.png", "2.JPG", "10.jpg", "doc.pdf", ToUtf8(L"表紙.gif")};
    CHECK(Names(folder.Path().wstring()) == expected);
    CHECK(Names(folder.Path().wstring() + L"\\") == expected);
}

TEST(ReadFolderReportsFileInfo)
{
    const TempFolder folder;
    folder.Write(L"1.jpg", std::vector<uint8_t>(1234));
    const std::wstring offline = folder.Write(L"2.jpg", std::vector<uint8_t>(10));
    CHECK(SetFileAttributesW(offline.c_str(), FILE_ATTRIBUTE_OFFLINE));
    const auto pages = ReadFolder(folder.Path().wstring(), {});
    CHECK(pages.size() == 2 && pages[0].bytes == 1234 && !pages[0].notDownloaded && pages[1].notDownloaded);
}

TEST(LocationProperties)
{
    CHECK(GetLocationKind(L"\\\\server\\share") == LocationKind::Network);
    CHECK_EQ(ReadConcurrency(L"\\\\server\\share"), 4);
    const int local = ReadConcurrency(std::filesystem::temp_directory_path().wstring());
    CHECK(local == 8 || local == 2 || local == 4);
    const MemoryStatus memory = GetMemoryStatus();
    CHECK(memory.installed > memory.available && memory.available > 0);
}

TEST(ReadFolderDetectsOverwrite)
{
    const TempFolder folder;
    const std::wstring path = folder.Write(L"1.jpg", std::vector<uint8_t>(10));
    const auto before = ReadFolder(folder.Path().wstring(), {});
    CHECK(before[0].modified != 0 && CompareFolders(before, ReadFolder(folder.Path().wstring(), {})).same);
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(2)); // 大きさは同じ
    CHECK(!CompareFolders(before, ReadFolder(folder.Path().wstring(), {})).same);
}

TEST(ReadFolderEmpty)
{
    const TempFolder folder;
    CHECK(ReadFolder(folder.Path().wstring(), {}).empty());
}

TEST(ReadFolderJapaneseAndLongPath)
{
    const TempFolder folder;
    std::wstring deep = L"\\\\?\\" + folder.Path().wstring();
    for (int i = 0; i < 6; ++i) {
        deep += L"\\写真" + std::wstring(60, L'x');
        CHECK(CreateDirectoryW(deep.c_str(), nullptr));
    }
    std::ofstream(std::filesystem::path(deep + L"\\1.jpg")).put('x');
    const std::wstring plain = deep.substr(4);
    CHECK(plain.size() > MAX_PATH);
    CHECK_EQ(ReadFolder(plain, {}).size(), 1u);
}

TEST(ReadFolderFailures)
{
    const TempFolder folder;
    CHECK(ReasonFor(folder.Path().wstring() + L"\\none") == LoadError::NotFound);
    CHECK(ReasonFor(folder.Write(L"1.jpg")) == LoadError::NotFolder);

    const DWORD drives = GetLogicalDrives();
    for (wchar_t letter = L'Z'; letter > L'C'; --letter)
        if ((drives & (1u << (letter - L'A'))) == 0) {
            CHECK(ReasonFor(std::wstring{letter} + L":\\photos") == LoadError::DriveMissing);
            break;
        }
}

TEST(ReadFolderAccessDenied)
{
    const TempFolder folder;
    const std::wstring path = folder.Path().wstring();
    CHECK(SetAccess(path, L"D:P(D;;CC;;;WD)(A;OICI;FA;;;WD)")); // 一覧の取得だけを拒否
    CHECK(ReasonFor(path) == LoadError::AccessDenied);
    CHECK(SetAccess(path, L"D:P(A;OICI;FA;;;WD)"));
}

TEST(ReadFolderStopsOnRequest)
{
    const TempFolder folder;
    folder.Write(L"1.jpg");
    std::stop_source stop;
    stop.request_stop();
    bool stopped = false;
    try {
        ReadFolder(folder.Path().wstring(), stop.get_token());
    } catch (const LoadFailure&) {
        stopped = true;
    }
    CHECK(stopped);
}

TEST(ErrorsAreClassified)
{
    using enum LoadError;
    const struct { DWORD code; LocationKind location; LoadError expected; } cases[] = {
        {ERROR_LOGON_FAILURE, LocationKind::Network, Authentication},
        {ERROR_ACCOUNT_LOCKED_OUT, LocationKind::Network, Authentication},
        {ERROR_BAD_NETPATH, LocationKind::Network, Unreachable},
        {ERROR_NETNAME_DELETED, LocationKind::Network, Unreachable},
        {ERROR_SEM_TIMEOUT, LocationKind::Network, Unreachable},
        {ERROR_NOT_READY, LocationKind::Removable, DriveMissing},
        {ERROR_PATH_NOT_FOUND, LocationKind::Removable, DriveMissing},
        {ERROR_PATH_NOT_FOUND, LocationKind::Fixed, NotFound},
        {ERROR_BAD_NET_NAME, LocationKind::Network, NotFound},
        {ERROR_CLOUD_FILE_NETWORK_UNAVAILABLE, LocationKind::Fixed, Download},
        {ERROR_CLOUD_FILE_PROVIDER_NOT_RUNNING, LocationKind::Fixed, Download},
        {ERROR_ACCESS_DENIED, LocationKind::Network, AccessDenied},
        {ERROR_SHARING_VIOLATION, LocationKind::Fixed, InUse},
        {ERROR_CRC, LocationKind::Fixed, ReadFailed},
        {ERROR_DIRECTORY, LocationKind::Fixed, NotFolder},
        {ERROR_NOT_ENOUGH_MEMORY, LocationKind::Fixed, OutOfMemory},
    };
    for (const auto& c : cases) CHECK_EQ(static_cast<int>(ClassifyError(c.code, c.location)), static_cast<int>(c.expected));
}

TEST(ExtendedPathForms)
{
    CHECK(ExtendedPath(L"C:\\a\\..\\b") == L"\\\\?\\C:\\b");
    CHECK(ExtendedPath(L"\\\\server\\share\\a") == L"\\\\?\\UNC\\server\\share\\a");
    CHECK(ExtendedPath(L"\\\\?\\C:\\a") == L"\\\\?\\C:\\a");
    CHECK(JoinPath(L"C:\\", L"1.jpg") == L"C:\\1.jpg");
    CHECK(JoinPath(L"C:\\a", L"1.jpg") == L"C:\\a\\1.jpg");
}

TEST(FolderNamesAndKeys)
{
    CHECK_EQ(PathKey(ToUtf8(L"C:\\写真\\Trip\\")), PathKey(ToUtf8(L"c:\\写真\\TRIP")));
    CHECK_EQ(PathKey("\\\\?\\UNC\\Nas\\a"), PathKey("\\\\NAS\\a"));
    CHECK(PathKey("C:\\a") != PathKey("C:\\a b"));
    CHECK(FolderName(L"C:\\写真\\旅行") == L"旅行" && FolderName(L"C:\\写真\\旅行\\") == L"旅行");
    CHECK(FolderName(L"C:\\") == L"C:\\" && FolderName(L"\\\\nas\\share") == L"share");
}