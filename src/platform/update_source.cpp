#include "platform/update_source.h"

#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/handles.h"
#include "platform/win_error.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <thread>

namespace iv {

namespace {

constexpr DWORD kMaxBytes = 64 << 10; // どちらのファイルも、ふつうは 1KB に満たない

// 読めなければ空
std::string ReadSmallFile(const std::wstring& path, bool mayBeMissing)
{
    const UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file) {
        const DWORD code = GetLastError();
        if (!mayBeMissing || (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)) LogFailure("CreateFileW", code, path.c_str());
        return {};
    }
    std::string text(kMaxBytes + 1, '\0');
    DWORD read = 0;
    if (!ReadFile(file.Get(), text.data(), static_cast<DWORD>(text.size()), &read, nullptr)) {
        LogFailure("ReadFile", GetLastError(), path.c_str());
        return {};
    }
    if (read > kMaxBytes) {
        LogFailure("ReadFile", ERROR_FILE_TOO_LARGE, path.c_str());
        return {};
    }
    text.resize(read);
    return text;
}

std::wstring Attribute(IXmlReader& reader, const wchar_t* name)
{
    const wchar_t* value = nullptr;
    UINT length = 0;
    std::wstring text;
    if (reader.MoveToAttributeByName(name, nullptr) == S_OK && SUCCEEDED(reader.GetValue(&value, &length))) text.assign(value, length);
    reader.MoveToElement();
    return text;
}

} // namespace

std::wstring FindUpdateSource(const std::wstring& folder)
{
    std::wstring path = ToWide(ReadSmallFile(JoinPath(folder, L"update-source.txt"), true));
    path.erase(path.find_last_not_of(L" \r\n") + 1);
    return path;
}

std::optional<AppVersion> ParseInstaller(std::string_view xml)
{
    Microsoft::WRL::ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(xml.data()), static_cast<UINT>(xml.size())));
    Microsoft::WRL::ComPtr<IXmlReader> reader; // 既定で、DTD を読まない
    if (!stream || FAILED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) || FAILED(reader->SetInput(stream.Get()))) return std::nullopt;
    std::optional<AppVersion> version;
    XmlNodeType type = XmlNodeType_None;
    HRESULT hr = S_OK;
    while ((hr = reader->Read(&type)) == S_OK) {
        if (type != XmlNodeType_Element) continue;
        UINT depth = 0;
        const wchar_t* name = nullptr;
        if (FAILED(reader->GetDepth(&depth)) || FAILED(reader->GetLocalName(&name, nullptr))) return std::nullopt;
        if (depth == 0 && std::wstring_view(name) != L"AppInstaller") return std::nullopt;
        if (depth != 1 || std::wstring_view(name) != L"MainPackage") continue;
        if (Attribute(*reader.Get(), L"Name") != L"ImageViewer" || Attribute(*reader.Get(), L"Publisher") != L"CN=ImageViewer") return std::nullopt;
        version = ParseVersion(ToUtf8(Attribute(*reader.Get(), L"Version")));
    }
    return hr == S_FALSE ? version : std::nullopt; // 終わりまで読めたときだけ信じる。書いている途中かもしれない
}

std::optional<AppVersion> ReadInstallerVersion(const std::wstring& installer)
{
    const std::string text = ReadSmallFile(installer, false);
    if (text.empty()) return std::nullopt;
    const std::optional<AppVersion> version = ParseInstaller(text);
    if (!version) LogFailure("ParseInstaller", ERROR_INVALID_DATA, installer.c_str());
    return version;
}

bool OpenInstaller(const std::wstring& installer)
{
    bool opened = false;
    std::thread([&] { // シェルの拡張は、STA で呼ぶ必要がある
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SHELLEXECUTEINFOW info{sizeof info};
        info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        info.lpFile = installer.c_str();
        info.nShow = SW_SHOWNORMAL;
        opened = ShellExecuteExW(&info) != FALSE;
        if (!opened) LogFailure("ShellExecuteExW", GetLastError(), installer.c_str());
        if (SUCCEEDED(com)) CoUninitialize();
    }).join();
    return opened;
}

} // namespace iv
