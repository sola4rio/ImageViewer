#include "ui/folder_picker.h"

#include "ui/resource.h"
#include "ui/window.h"

#include <shobjidl.h>
#include <wrl/client.h>

#include <memory>

namespace iv {

namespace {

using Microsoft::WRL::ComPtr;

std::vector<std::wstring> Pick(HWND owner, const std::wstring& start, FILEOPENDIALOGOPTIONS several)
{
    const auto check = [owner](HRESULT hr, const char* api) {
        if (SUCCEEDED(hr)) return true;
        if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            LogFailure(api, static_cast<DWORD>(hr));
            MessageBoxW(owner, LoadText(IDS_OPEN_FAILED).c_str(), LoadText(IDS_APP_NAME).c_str(), MB_OK | MB_ICONWARNING);
        }
        return false;
    };
    ComPtr<IFileOpenDialog> dialog;
    if (!check(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)), "FileOpenDialog")) return {};
    if (!check(dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | several), "IFileDialog::SetOptions")) return {};
    if (!start.empty()) { // 使えなければ、Windows の既定の場所で開く
        ComPtr<IShellItem> folder;
        HRESULT hr = SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&folder));
        if (SUCCEEDED(hr)) hr = dialog->SetFolder(folder.Get());
        if (FAILED(hr)) LogFailure("IFileDialog::SetFolder", static_cast<DWORD>(hr));
    }
    if (!check(dialog->Show(owner), "IFileDialog::Show")) return {};
    ComPtr<IShellItemArray> items;
    if (!check(dialog->GetResults(&items), "IFileOpenDialog::GetResults")) return {};
    DWORD count = 0;
    if (!check(items->GetCount(&count), "IShellItemArray::GetCount")) return {};
    std::vector<std::wstring> paths;
    for (DWORD i = 0; i < count; ++i) {
        ComPtr<IShellItem> item;
        if (!check(items->GetItemAt(i, &item), "IShellItemArray::GetItemAt")) return {};
        PWSTR path = nullptr;
        if (!check(item->GetDisplayName(SIGDN_FILESYSPATH, &path), "IShellItem::GetDisplayName")) return {};
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> text(path, CoTaskMemFree);
        paths.emplace_back(path);
    }
    return paths;
}

} // namespace

std::optional<std::wstring> PickFolder(HWND owner)
{
    std::vector<std::wstring> paths = Pick(owner, {}, 0);
    return paths.empty() ? std::nullopt : std::optional(std::move(paths.front()));
}

std::vector<std::wstring> PickFolders(HWND owner, const std::wstring& start) { return Pick(owner, start, FOS_ALLOWMULTISELECT); }

} // namespace iv
