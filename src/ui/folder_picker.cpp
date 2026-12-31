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

// 標準の画面を出し、選んだ場所を返す。取り消したら空。開けなければ、failed の文で知らせる
std::vector<std::wstring> Pick(HWND owner, const CLSID& type, UINT failed, const std::function<HRESULT(IFileDialog&)>& prepare)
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
    if (!check(CoCreateInstance(type, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)), "CoCreateInstance(IFileDialog)")) return {};
    if (!check(prepare(*dialog.Get()), "IFileDialog")) return {};
    if (!check(dialog->Show(owner), "IFileDialog::Show")) return {};

    std::vector<ComPtr<IShellItem>> items;
    ComPtr<IFileOpenDialog> open;
    if (SUCCEEDED(dialog.As(&open))) { // 複数を選べるのは、開く画面だけ
        ComPtr<IShellItemArray> chosen;
        DWORD count = 0;
        if (!check(open->GetResults(&chosen), "IFileOpenDialog::GetResults")) return {};
        if (!check(chosen->GetCount(&count), "IShellItemArray::GetCount")) return {};
        items.resize(count);
        for (DWORD i = 0; i < count; ++i)
            if (!check(chosen->GetItemAt(i, &items[i]), "IShellItemArray::GetItemAt")) return {};
    } else if (!check(dialog->GetResult(&items.emplace_back()), "IFileDialog::GetResult")) {
        return {};
    }
    std::vector<std::wstring> paths;
    for (const ComPtr<IShellItem>& item : items) {
        PWSTR path = nullptr;
        if (!check(item->GetDisplayName(SIGDN_FILESYSPATH, &path), "IShellItem::GetDisplayName")) return {};
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> text(path, CoTaskMemFree);
        paths.emplace_back(path);
    }
    return paths;
}

std::optional<std::wstring> First(std::vector<std::wstring> paths) { return paths.empty() ? std::nullopt : std::optional(std::move(paths.front())); }

constexpr FILEOPENDIALOGOPTIONS kFolder = FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;

} // namespace

std::optional<std::wstring> PickFolder(HWND owner)
{
    return First(Pick(owner, CLSID_FileOpenDialog, IDS_OPEN_FAILED, [](IFileDialog& dialog) { return dialog.SetOptions(kFolder); }));
}

std::vector<std::wstring> PickFolders(HWND owner, const std::wstring& start)
{
    return Pick(owner, CLSID_FileOpenDialog, IDS_OPEN_FAILED, [&start](IFileDialog& dialog) {
        if (!start.empty()) { // 使えなければ、Windows の既定の場所で開く
            ComPtr<IShellItem> folder;
            HRESULT hr = SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&folder));
            if (SUCCEEDED(hr)) hr = dialog.SetFolder(folder.Get());
            if (FAILED(hr)) LogFailure("IFileDialog::SetFolder", static_cast<DWORD>(hr));
        }
        return dialog.SetOptions(kFolder | FOS_ALLOWMULTISELECT);
    });
}

std::optional<std::wstring> PickCsvFile(HWND owner)
{
    return First(Pick(owner, CLSID_FileSaveDialog, IDS_SAVE_DIALOG_FAILED, [](IFileDialog& dialog) {
        const std::wstring type = LoadText(IDS_EXPORT_TYPE);
        const COMDLG_FILTERSPEC types[] = {{type.c_str(), L"*.csv"}};
        HRESULT hr = dialog.SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT | FOS_NOREADONLYRETURN);
        if (SUCCEEDED(hr)) hr = dialog.SetFileTypes(1, types);
        if (SUCCEEDED(hr)) hr = dialog.SetDefaultExtension(L"csv");
        if (SUCCEEDED(hr)) hr = dialog.SetFileName(LoadText(IDS_EXPORT_NAME).c_str());
        return hr;
    }));
}

} // namespace iv
