#include "ui/folder_picker.h"

#include "ui/resource.h"
#include "ui/window.h"

#include <shobjidl.h>
#include <wrl/client.h>

#include <functional>
#include <memory>

namespace iv {

namespace {

using Microsoft::WRL::ComPtr;

// 標準の画面を出し、選んだ場所を返す。開けなければ、failed の文で知らせる
std::optional<std::wstring> Pick(HWND owner, const CLSID& type, UINT failed, const std::function<HRESULT(IFileDialog&)>& prepare)
{
    const auto check = [owner, failed](HRESULT hr, const char* api) {
        if (SUCCEEDED(hr)) return true;
        if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            LogFailure(api, static_cast<DWORD>(hr));
            MessageBoxW(owner, LoadText(failed).c_str(), LoadText(IDS_APP_NAME).c_str(), MB_OK | MB_ICONWARNING);
        }
        return false;
    };
    ComPtr<IFileDialog> dialog;
    if (!check(CoCreateInstance(type, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)), "CoCreateInstance(IFileDialog)")) return std::nullopt;
    if (!check(prepare(*dialog.Get()), "IFileDialog")) return std::nullopt;
    if (!check(dialog->Show(owner), "IFileDialog::Show")) return std::nullopt;
    ComPtr<IShellItem> item;
    if (!check(dialog->GetResult(&item), "IFileDialog::GetResult")) return std::nullopt;
    PWSTR path = nullptr;
    if (!check(item->GetDisplayName(SIGDN_FILESYSPATH, &path), "IShellItem::GetDisplayName")) return std::nullopt;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> text(path, CoTaskMemFree);
    return std::wstring(path);
}

} // namespace

std::optional<std::wstring> PickFolder(HWND owner)
{
    return Pick(owner, CLSID_FileOpenDialog, IDS_OPEN_FAILED, [](IFileDialog& dialog) { return dialog.SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST); });
}

std::optional<std::wstring> PickCsvFile(HWND owner)
{
    return Pick(owner, CLSID_FileSaveDialog, IDS_SAVE_DIALOG_FAILED, [](IFileDialog& dialog) {
        const std::wstring type = LoadText(IDS_EXPORT_TYPE);
        const COMDLG_FILTERSPEC types[] = {{type.c_str(), L"*.csv"}};
        HRESULT hr = dialog.SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT | FOS_NOREADONLYRETURN);
        if (SUCCEEDED(hr)) hr = dialog.SetFileTypes(1, types);
        if (SUCCEEDED(hr)) hr = dialog.SetDefaultExtension(L"csv");
        if (SUCCEEDED(hr)) hr = dialog.SetFileName(LoadText(IDS_EXPORT_NAME).c_str());
        return hr;
    });
}

} // namespace iv
