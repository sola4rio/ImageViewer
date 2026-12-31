#include "core/utf8.h"
#include "platform/file_deleter.h"
#include "platform/folder_reader.h"
#include "temp_folder.h"
#include "test.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <propkey.h> // shobjidl.h の後でないと、使えない
#include <wrl/client.h>

#include <algorithm>
#include <map>

using namespace iv;
using iv::test::TempFolder;
using Microsoft::WRL::ComPtr;

namespace {

using Names = std::vector<std::string>;
const std::vector<uint8_t> kThree{1, 2, 3}, kFour{1, 2, 3, 4};

// フォルダーにある画像すべての印
std::vector<FileMark> MarkAll(const TempFolder& folder)
{
    std::vector<FileMark> marks;
    for (const PageInfo& page : ReadFolder(folder.Path().wstring(), {})) marks.push_back({page.name, page.bytes, page.modified});
    std::ranges::sort(marks, {}, &FileMark::name);
    return marks;
}

Names Left(const TempFolder& folder)
{
    Names names;
    for (const auto& entry : std::filesystem::directory_iterator(folder.Path())) names.push_back(ToUtf8(entry.path().filename().wstring()));
    std::ranges::sort(names);
    return names;
}

DeletionResult Delete(const TempFolder& folder, const std::vector<FileMark>& marks, DeleteMethod method = DeleteMethod::Permanent)
{
    size_t advanced = 0;
    DeletionResult result = DeleteFiles(folder.Path().wstring(), marks, method, [&] { ++advanced; }, {});
    CHECK_EQ(advanced, result.deleted.size() + result.changed.size() + result.missing.size() + result.failed);
    return result;
}

// このテストが folder からごみ箱へ移したものだけを探し、名前と中身の大きさを返してから消す。ほかのものには触れない。
std::map<std::string, uint64_t> TakeRecycled(const TempFolder& folder)
{
    std::map<std::string, uint64_t> found;
    wchar_t path[MAX_PATH]{}; // 一時フォルダーは RUNNER~1 のような短い名前のことがある。ごみ箱は長い名前で覚える
    CHECK(GetLongPathNameW(folder.Path().c_str(), path, MAX_PATH) > 0);
    ComPtr<IShellItem> bin;
    ComPtr<IEnumShellItems> items;
    ComPtr<IFileOperation> cleanup;
    if (!CHECK(SUCCEEDED(SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&bin)))) ||
        !CHECK(SUCCEEDED(bin->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) ||
        !CHECK(SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&cleanup)))))
        return found;
    cleanup->SetOperationFlags(FOF_NO_UI);
    for (ComPtr<IShellItem> item; items->Next(1, item.ReleaseAndGetAddressOf(), nullptr) == S_OK;) {
        ComPtr<IShellItem2> details;
        wchar_t* from = nullptr;
        constexpr PROPERTYKEY kDeletedFrom{{0x9B174B33, 0x40FF, 0x11D2, {0xA2, 0x7E, 0x00, 0xC0, 0x4F, 0xC3, 0x08, 0x71}}, 2}; // System.Recycle.DeletedFrom
        if (FAILED(item.As(&details)) || FAILED(details->GetString(kDeletedFrom, &from))) continue;
        const std::wstring original(from);
        CoTaskMemFree(from);
        if (_wcsicmp(original.c_str(), path) != 0) continue;
        wchar_t* name = nullptr;
        ULONGLONG size = 0;
        if (!CHECK(SUCCEEDED(details->GetString(PKEY_ItemNameDisplay, &name)))) continue;
        details->GetUInt64(PKEY_Size, &size);
        found[ToUtf8(name)] = size;
        CoTaskMemFree(name);
        cleanup->DeleteItem(item.Get(), nullptr);
    }
    if (!found.empty()) CHECK(SUCCEEDED(cleanup->PerformOperations()));
    return found;
}

} // namespace

TEST(MarkedFilesAreDeletedPermanently)
{
    const TempFolder folder;
    for (const wchar_t* name : {L"1.jpg", L"2.jpg", L"10.jpg", L"写真.png", L"memo.txt"}) folder.Write(name, kThree);
    std::vector<FileMark> marks = MarkAll(folder);
    CHECK_EQ(marks.size(), 4u); // 画像でないものには、印が付かない
    std::erase_if(marks, [](const FileMark& mark) { return mark.name == "2.jpg"; });
    const DeletionPlan plan = PlanDeletion(folder.Path().wstring(), marks, {});
    CHECK(plan.error == LoadError::None && plan.targets == marks && plan.changed.empty() && plan.missing.empty() && plan.pages->size() == 4);
    CHECK_EQ(Left(folder).size(), 5u); // 確かめるだけでは、何も消さない
    const DeletionResult result = Delete(folder, plan.targets);
    CHECK(result.deleted == (Names{"1.jpg", "10.jpg", "写真.png"}) && result.failed == 0 && !result.stopped);
    CHECK(Left(folder) == (Names{"2.jpg", "memo.txt"}));
}

TEST(ChangedFilesAreNotDeleted)
{
    const TempFolder folder;
    for (const wchar_t* name : {L"1.jpg", L"2.jpg", L"3.jpg", L"4.jpg"}) folder.Write(name, kThree);
    std::vector<FileMark> marks = MarkAll(folder);
    folder.Write(L"1.jpg", kFour); // 大きさが変わった
    std::filesystem::last_write_time(folder.Path() / L"2.jpg", std::filesystem::file_time_type::clock::now() - std::chrono::hours(1)); // 日時だけが変わった
    std::filesystem::remove(folder.Path() / L"3.jpg");
    const DeletionPlan plan = PlanDeletion(folder.Path().wstring(), marks, {});
    CHECK(plan.targets.size() == 1 && plan.changed == (Names{"1.jpg", "2.jpg"}) && plan.missing == Names{"3.jpg"});
    // 確認画面を出している間に変わったときのため、直前にも確かめる
    for (const DeleteMethod method : {DeleteMethod::Recycle, DeleteMethod::Permanent}) {
        const DeletionResult result = Delete(folder, {marks[0], marks[1], marks[2]}, method);
        CHECK(result.deleted.empty() && result.changed == (Names{"1.jpg", "2.jpg"}) && result.missing == Names{"3.jpg"} && result.failed == 0);
    }
    CHECK(Left(folder) == (Names{"1.jpg", "2.jpg", "4.jpg"}));
}

TEST(LockedFilesAreSkipped)
{
    const TempFolder folder;
    for (const wchar_t* name : {L"1.jpg", L"2.jpg", L"3.jpg"}) folder.Write(name, kThree);
    const std::vector<FileMark> marks = MarkAll(folder);
    const auto open = [&](const wchar_t* name, DWORD share) {
        return CreateFileW((folder.Path() / name).c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
    };
    const HANDLE locked = open(L"1.jpg", FILE_SHARE_READ);
    CHECK(SetFileAttributesW((folder.Path() / L"2.jpg").c_str(), FILE_ATTRIBUTE_READONLY));
    const HANDLE reading = open(L"3.jpg", FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE); // 先読みと同じ開き方。消すのを妨げない
    CHECK(locked != INVALID_HANDLE_VALUE && reading != INVALID_HANDLE_VALUE);
    DeletionResult result = Delete(folder, marks);
    CloseHandle(locked);
    CloseHandle(reading);
    CHECK(result.deleted == Names{"3.jpg"} && result.failed == 2 && result.reason == LoadError::InUse); // 残りも続ける
    CHECK(Left(folder) == (Names{"1.jpg", "2.jpg"}));
    result = Delete(folder, {marks[1]});
    CHECK(result.failed == 1 && result.reason == LoadError::AccessDenied);
    SetFileAttributesW((folder.Path() / L"2.jpg").c_str(), FILE_ATTRIBUTE_NORMAL);
}

// 記録ファイルが書き換えられていても、フォルダーの外のファイルや、フォルダーは消さない。
TEST(OnlyFilesInsideFolderAreDeleted)
{
    const TempFolder outer, folder;
    outer.Write(L"1.jpg", kThree);
    std::filesystem::create_directory(folder.Path() / L"sub.jpg");
    const FileMark mark = MarkAll(outer)[0];
    std::vector<FileMark> marks;
    for (const std::wstring& name : {L"..\\" + outer.Path().filename().wstring() + L"\\1.jpg", (outer.Path() / L"1.jpg").wstring(), std::wstring(L"../1.jpg"), std::wstring(L"1.jpg:x")})
        marks.push_back({ToUtf8(name), mark.bytes, mark.modified});
    CHECK_EQ(PlanDeletion(folder.Path().wstring(), marks, {}).missing.size(), marks.size());
    CHECK_EQ(Delete(folder, marks).failed, marks.size());
    CHECK_EQ(Delete(folder, {{"sub.jpg", 0, 0}}).deleted.size(), 0u);
    CHECK(Left(outer) == Names{"1.jpg"} && Left(folder) == Names{"sub.jpg"});
}

TEST(LinksAreNotDeleted)
{
    const TempFolder outer, folder;
    const std::wstring original = outer.Write(L"1.jpg", kThree);
    if (!CreateSymbolicLinkW((folder.Path() / L"link.jpg").c_str(), original.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        std::printf("skipped: symbolic links need the developer mode or an administrator\n");
        return;
    }
    const std::vector<PageInfo> pages = ReadFolder(folder.Path().wstring(), {});
    CHECK(pages.size() == 1 && pages[0].link && !ReadFolder(outer.Path().wstring(), {})[0].link);
    const std::vector<FileMark> marks = MarkAll(folder);
    CHECK(PlanDeletion(folder.Path().wstring(), marks, {}).changed == Names{"link.jpg"});
    for (const DeleteMethod method : {DeleteMethod::Recycle, DeleteMethod::Permanent}) CHECK(Delete(folder, marks, method).changed == Names{"link.jpg"});
    CHECK(Left(folder) == Names{"link.jpg"} && Left(outer) == Names{"1.jpg"});
}

TEST(DeletionStopsWhenAsked)
{
    const TempFolder folder;
    for (int i = 0; i < 20; ++i) folder.Write(std::to_wstring(i) + L".jpg", kThree);
    std::stop_source stop;
    size_t advanced = 0;
    const DeletionResult result = DeleteFiles(folder.Path().wstring(), MarkAll(folder), DeleteMethod::Permanent, [&] { if (++advanced == 5) stop.request_stop(); }, stop.get_token());
    CHECK(result.stopped && result.deleted.size() == 5 && result.failed == 0);
    CHECK_EQ(Left(folder).size(), 15u);
}

TEST(UnreachableFolderIsNotPlanned)
{
    const TempFolder folder;
    const DeletionPlan plan = PlanDeletion((folder.Path() / L"none").wstring(), {{"1.jpg", 1, 1}}, {});
    CHECK(plan.error == LoadError::NotFound && plan.targets.empty() && plan.missing.empty()); // 印は残す
    const DeletionPlan network = PlanDeletion(L"\\\\?\\UNC\\localhost\\none$\\a", {{"1.jpg", 1, 1}}, {});
    CHECK(network.error != LoadError::None && network.targets.empty());
}

TEST(MarkedFilesGoToRecycleBin)
{
    const TempFolder folder;
    folder.Write(L"1.jpg", kThree);
    folder.Write(L"写真.png", kFour);
    folder.Write(L"3.jpg", kThree);
    std::vector<FileMark> marks = MarkAll(folder);
    std::erase_if(marks, [](const FileMark& mark) { return mark.name == "3.jpg"; });
    if (PlanDeletion(folder.Path().wstring(), marks, {}).method != DeleteMethod::Recycle) {
        std::printf("skipped: no recycle bin on this drive\n");
        return;
    }
    const DeletionResult result = Delete(folder, marks, DeleteMethod::Recycle);
    CHECK(result.deleted == (Names{"1.jpg", "写真.png"}) && result.failed == 0);
    CHECK(Left(folder) == Names{"3.jpg"});
    CHECK_EQ(TakeRecycled(folder).size(), 2u); // 完全に消したのではない
    CHECK(TakeRecycled(folder).empty());
}
