#include "platform/sign_in.h"

#include "platform/win_error.h"

#include <winnetwk.h>

#include <algorithm>

namespace iv {

std::wstring ShareName(const std::wstring& path)
{
    std::wstring name = path;
    if (name.starts_with(L"\\\\?\\UNC\\")) name = L"\\\\" + name.substr(8);
    if (name.size() >= 2 && name[1] == L':') { // ネットワークドライブなら、割り当てた共有を調べる
        std::wstring remote(1024, L'\0');
        DWORD length = static_cast<DWORD>(remote.size());
        const DWORD code = WNetGetConnectionW(name.substr(0, 2).c_str(), remote.data(), &length);
        if (code != NO_ERROR && code != ERROR_CONNECTION_UNAVAIL) return {};
        remote.resize(wcsnlen(remote.c_str(), remote.size()));
        name = std::move(remote);
    }
    if (!name.starts_with(L"\\\\") || name.starts_with(L"\\\\?\\")) return {};
    const size_t share = name.find(L'\\', 2);
    if (share == std::wstring::npos) return name;
    return name.substr(0, name.find(L'\\', share + 1));
}

SignInResult SignIn(HWND owner, const std::wstring& path)
{
    std::wstring share = ShareName(path);
    if (share.empty()) return SignInResult::Failed;
    NETRESOURCEW resource{};
    resource.dwType = RESOURCETYPE_DISK;
    resource.lpRemoteName = share.data();
    const DWORD code = WNetAddConnection3W(owner, &resource, nullptr, nullptr, CONNECT_INTERACTIVE | CONNECT_PROMPT | CONNECT_TEMPORARY);
    if (code == NO_ERROR) return SignInResult::Connected;
    if (code == ERROR_CANCELLED) return SignInResult::Cancelled;
    LogFailure("WNetAddConnection3W", code, share.c_str());
    return SignInResult::Failed;
}

} // namespace iv
