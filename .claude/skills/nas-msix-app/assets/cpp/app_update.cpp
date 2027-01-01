#include "app_update.h"

#include <objbase.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <charconv>
#include <thread>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "xmllite.lib")

namespace app_update {

namespace {

constexpr wchar_t kPackageName[] = L"@@NAME@@";
constexpr wchar_t kPublisher[] = L"CN=@@NAME@@";
constexpr DWORD kMaxBytes = 64 << 10; // どちらのファイルも、ふつうは 1KB に満たない

void Report(LogFailure log, const char* api, DWORD code, const std::wstring& path)
{
    if (log) log(api, code, path.c_str());
}

// 読めなければ空
std::string ReadSmallFile(const std::wstring& path, bool mayBeMissing, LogFailure log)
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (!mayBeMissing || (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND)) Report(log, "CreateFileW", code, path);
        return {};
    }
    struct Closer {
        HANDLE handle;
        ~Closer() { CloseHandle(handle); }
    } const closer{file};
    std::string text(kMaxBytes + 1, '\0');
    DWORD read = 0;
    if (!ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr)) {
        Report(log, "ReadFile", GetLastError(), path);
        return {};
    }
    if (read > kMaxBytes) {
        Report(log, "ReadFile", ERROR_FILE_TOO_LARGE, path);
        return {};
    }
    text.resize(read);
    return text;
}

std::wstring ToWide(std::string_view text)
{
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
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

std::optional<Version> ParseVersion(std::string_view text)
{
    Version version;
    size_t count = 0;
    const char* at = text.data();
    const char* const end = at + text.size();
    while (count < version.parts.size()) {
        const auto [next, error] = std::from_chars(at, end, version.parts[count]);
        if (error != std::errc()) return std::nullopt; // 数字でないか、65535 を超える
        ++count;
        if (next == end) return count >= 3 ? std::optional(version) : std::nullopt;
        if (*next != '.') return std::nullopt;
        at = next + 1;
    }
    return std::nullopt; // 5つ以上ある
}

std::string FormatVersion(const Version& version)
{
    std::string text;
    for (size_t i = 0; i < (version.parts[3] ? 4u : 3u); ++i) text += (i ? "." : "") + std::to_string(version.parts[i]);
    return text;
}

std::wstring FindSource(const std::wstring& folder, LogFailure log)
{
    std::wstring path = ToWide(ReadSmallFile(folder + L"\\update-source.txt", true, log));
    path.erase(path.find_last_not_of(L" \r\n") + 1);
    return path;
}

std::optional<Version> ParseInstaller(std::string_view xml)
{
    Microsoft::WRL::ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(xml.data()), static_cast<UINT>(xml.size())));
    Microsoft::WRL::ComPtr<IXmlReader> reader; // 既定で、DTD を読まない
    if (!stream || FAILED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) || FAILED(reader->SetInput(stream.Get()))) return std::nullopt;
    std::optional<Version> version;
    XmlNodeType type = XmlNodeType_None;
    HRESULT hr = S_OK;
    while ((hr = reader->Read(&type)) == S_OK) {
        if (type != XmlNodeType_Element) continue;
        UINT depth = 0;
        const wchar_t* name = nullptr;
        if (FAILED(reader->GetDepth(&depth)) || FAILED(reader->GetLocalName(&name, nullptr))) return std::nullopt;
        if (depth == 0 && std::wstring_view(name) != L"AppInstaller") return std::nullopt;
        if (depth != 1 || std::wstring_view(name) != L"MainPackage") continue;
        if (Attribute(*reader.Get(), L"Name") != kPackageName || Attribute(*reader.Get(), L"Publisher") != kPublisher) return std::nullopt;
        std::string text;
        for (const wchar_t c : Attribute(*reader.Get(), L"Version")) text += c < 128 ? static_cast<char>(c) : '?';
        version = ParseVersion(text);
    }
    return hr == S_FALSE ? version : std::nullopt; // 終わりまで読めたときだけ信じる。書いている途中かもしれない
}

std::optional<Version> ReadInstallerVersion(const std::wstring& installer, LogFailure log)
{
    const std::string text = ReadSmallFile(installer, false, log);
    if (text.empty()) return std::nullopt;
    const std::optional<Version> version = ParseInstaller(text);
    if (!version) Report(log, "ParseInstaller", ERROR_INVALID_DATA, installer);
    return version;
}

bool OpenInstaller(const std::wstring& installer, LogFailure log)
{
    bool opened = false;
    std::thread([&] { // シェルの拡張は、STA で呼ぶ必要がある
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SHELLEXECUTEINFOW info{sizeof info};
        info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        info.lpFile = installer.c_str();
        info.nShow = SW_SHOWNORMAL;
        opened = ShellExecuteExW(&info) != FALSE;
        if (!opened) Report(log, "ShellExecuteExW", GetLastError(), installer);
        if (SUCCEEDED(com)) CoUninitialize();
    }).join();
    return opened;
}

} // namespace app_update
