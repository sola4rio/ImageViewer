#include "platform/update_source.h"
#include "temp_folder.h"
#include "test.h"

#include <string>
#include <thread>

using namespace iv;
using namespace iv::test;

namespace {

std::string Installer(const std::string& version, const std::string& name = "ImageViewer", const std::string& publisher = "CN=ImageViewer")
{
    return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<AppInstaller xmlns=\"http://schemas.microsoft.com/appx/appinstaller/2021\" Version=\"9.9.9.9\" Uri=\"\\\\nas\\a &amp; b\\ImageViewer.appinstaller\">\n"
           "  <MainPackage Name=\"" + name + "\" Publisher=\"" + publisher + "\" Version=\"" + version + "\" ProcessorArchitecture=\"x64\" Uri=\"x\"/>\n</AppInstaller>\n";
}

std::wstring Write(const TempFolder& folder, const wchar_t* name, const std::string& text) { return folder.Write(name, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}); }

} // namespace

TEST(InstallerFileGivesVersion)
{
    CHECK(ParseInstaller(Installer("1.10.0.0")) == ParseVersion("1.10.0"));
    CHECK(ParseInstaller("\xEF\xBB\xBF" + Installer("1.2.3.0")) == ParseVersion("1.2.3")); // BOM 付き
    CHECK(ParseInstaller("<!-- <MainPackage Version=\"3.0.0.0\"/> -->" + Installer("1.2.3.0").substr(39)) == ParseVersion("1.2.3"));
}

TEST(BrokenInstallerFilesAreRefused)
{
    const std::string good = Installer("1.2.3.0");
    CHECK(!ParseInstaller(""));
    CHECK(!ParseInstaller("not xml"));
    CHECK(!ParseInstaller(std::string("\0\0\0\0", 4)));
    CHECK(!ParseInstaller(good.substr(0, good.size() - 5))); // 書いている途中
    CHECK(!ParseInstaller(Installer("1.2.x")));
    CHECK(!ParseInstaller(Installer("")));
    CHECK(!ParseInstaller(Installer("1.2.3.0", "OtherApp")));
    CHECK(!ParseInstaller(Installer("1.2.3.0", "ImageViewer", "CN=Other")));
    CHECK(!ParseInstaller("<Other><MainPackage Name=\"ImageViewer\" Publisher=\"CN=ImageViewer\" Version=\"1.2.3.0\"/></Other>"));
    CHECK(!ParseInstaller("<AppInstaller/>"));
    CHECK(!ParseInstaller("<!DOCTYPE a [<!ENTITY b \"c\">]>" + good.substr(39)));
}

TEST(InstallerFileIsReadFromFolder)
{
    const TempFolder folder;
    const std::wstring path = Write(folder, L"ImageViewer.appinstaller", Installer("2.0.1.0"));
    CHECK(ReadInstallerVersion(path) == ParseVersion("2.0.1"));
    CHECK(!ReadInstallerVersion((folder.Path() / L"none.appinstaller").wstring()));
    CHECK(!ReadInstallerVersion((folder.Path() / L"none" / L"none.appinstaller").wstring()));
    CHECK(!ReadInstallerVersion(folder.Path().wstring())); // フォルダー
    CHECK(!ReadInstallerVersion(Write(folder, L"large.appinstaller", Installer("2.0.1.0") + std::string(100 << 10, ' '))));
}

TEST(UpdateSourceIsReadFromPackage)
{
    const TempFolder folder;
    CHECK(FindUpdateSource(folder.Path().wstring()).empty()); // インストールしていない
    Write(folder, L"update-source.txt", "\\\\nas\\\xE3\x82\xA2\xE3\x83\x97\xE3\x83\xAA\\ImageViewer.appinstaller\n");
    CHECK(FindUpdateSource(folder.Path().wstring()) == L"\\\\nas\\アプリ\\ImageViewer.appinstaller");
}

TEST(MissingInstallerIsNotOpened)
{
    const TempFolder folder;
    CHECK(!OpenInstaller((folder.Path() / L"none.appinstaller").wstring()));
}
