#pragma once

#include "ui/window.h"

#include <windows.h>
#include <commctrl.h>

#include <iterator>
#include <string>

namespace iv {

// 元に戻しにくい操作の前に尋ねる。action のボタンを押したら true。初めに選んであるのは「キャンセル」
inline bool Confirm(HWND owner, const std::wstring& title, const std::wstring& text, const std::wstring& detail, const std::wstring& action)
{
    const TASKDIALOG_BUTTON buttons[] = {{IDOK, action.c_str()}};
    TASKDIALOGCONFIG config{sizeof config};
    config.hwndParent = owner;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    config.pszWindowTitle = title.c_str();
    config.pszMainIcon = TD_WARNING_ICON;
    config.pszMainInstruction = text.c_str();
    config.pszContent = detail.c_str();
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = IDCANCEL;
    int pressed = 0;
    if (const HRESULT hr = TaskDialogIndirect(&config, &pressed, nullptr, nullptr); FAILED(hr)) {
        LogFailure("TaskDialogIndirect", static_cast<DWORD>(hr));
        return false; // 確認できなければ、行わない
    }
    return pressed == IDOK;
}

} // namespace iv
