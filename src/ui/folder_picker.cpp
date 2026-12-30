#include "ui/folder_picker.h"

#include "ui/resource.h"
#include "ui/window.h"

#include <shobjidl.h>
#include <wrl/client.h>

#include <memory>

namespace iv {

std::optional<std::wstring> PickFolder(HWND owner)
{
    using Microsoft::WRL::ComPtr;
    const auto check = [owner](HRESULT hr, const char* api) {
        if (SUCCEEDED(hr)) return true;
        if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            LogFailure(api, static_cast<DWORD>(hr));
            MessageBoxW(owner, LoadText(IDS_OPEN_FAILED).c_str(), LoadText(IDS_APP_NAME).c_str(), MB_OK | MB_ICONWARNING);
        }
        return false;
    };
    ComPtr<IFileOpenDialog> dialog;
    if (!check(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)), "FileOpenDialog")) return std::nullopt;
    if (!check(dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST), "IFileDialog::SetOptions")) return std::nullopt;
    if (!check(dialog->Show(owner), "IFileDialog::Show")) return std::nullopt;
    ComPtr<IShellItem> item;
    if (!check(dialog->GetResult(&item), "IFileDialog::GetResult")) return std::nullopt;
    PWSTR path = nullptr;
    if (!check(item->GetDisplayName(SIGDN_FILESYSPATH, &path), "IShellItem::GetDisplayName")) return std::nullopt;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> text(path, CoTaskMemFree);
    return std::wstring(path);
}

} // namespace iv
