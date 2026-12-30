#include "core/utf8.h"
#include "platform/copy_folder.h"
#include "platform/folder_reader.h"
#include "temp_folder.h"
#include "test.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace iv;
using namespace iv::test;

namespace {
namespace fs = std::filesystem;
std::string Key(const fs::path& path) { return PathKey(ToUtf8(path.wstring())); }
} // namespace

TEST(UsableCopyFolderIsCreated)
{
    const TempFolder temp;
    const fs::path folder = temp.Path() / L"new" / L"複製";
    CHECK(CheckCopyFolder(folder.wstring(), {Key(temp.Path() / L"new" / L"複製2"), "\\\\nas\\a"}) == FolderProblem::None);
    CHECK(fs::is_directory(folder) && fs::is_empty(folder));
}

TEST(UnusableCopyFolderIsRejected)
{
    const TempFolder temp;
    CHECK(CheckCopyFolder(L"", {}) == FolderProblem::Invalid && CheckCopyFolder(L"copies", {}) == FolderProblem::Invalid && CheckCopyFolder(L"C:", {}) == FolderProblem::Invalid);
    CHECK(CheckCopyFolder(L"\\\\nas\\a", {}) == FolderProblem::Network);
    CHECK(CheckCopyFolder(L"\\\\?\\UNC\\nas\\a", {}) == FolderProblem::Network);
    const fs::path opened = temp.Path() / L"写真";
    fs::create_directories(opened);
    const std::vector<std::string> list{"d:\\ほか", Key(opened)};
    for (const fs::path& path : {opened, opened / L"copies", temp.Path()}) CHECK(CheckCopyFolder(path.wstring(), list) == FolderProblem::Overlap);
    CHECK(!fs::exists(opened / L"copies"));
    std::ofstream(temp.Path() / L"file") << "x";
    CHECK(CheckCopyFolder((temp.Path() / L"file").wstring(), {}) == FolderProblem::NotWritable);
    CHECK(CheckCopyFolder((temp.Path() / L"file" / L"copies").wstring(), {}) == FolderProblem::NotWritable);
    CHECK(fs::exists(temp.Path() / L"file"));
}

TEST(LinkedCopyFolderIsResolved)
{
    // リンクの名前は違っても、開いているフォルダーの中を指している
    const TempFolder temp;
    const fs::path opened = temp.Path() / L"写真", link = temp.Path() / L"link";
    fs::create_directories(opened);
    CHECK(_wsystem((L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + opened.wstring() + L"\" >nul").c_str()) == 0);
    CHECK(CheckCopyFolder(link.wstring(), {Key(fs::canonical(opened))}) == FolderProblem::Overlap);
    CHECK(CheckCopyFolder((link / L"copies").wstring(), {Key(fs::canonical(opened))}) == FolderProblem::Overlap);
    CHECK(fs::is_empty(opened)); // 確かめるために作ったフォルダーを残さない
    fs::remove(link);
}
