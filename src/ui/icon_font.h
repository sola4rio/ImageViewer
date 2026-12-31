#pragma once

#include "platform/handles.h"

#include <windows.h>

namespace iv {

// GDI オブジェクトを選び、抜けるときに元へ戻す
class SelectScope {
public:
    SelectScope(HDC dc, HGDIOBJ object) : dc_(dc), previous_(SelectObject(dc, object)) {}
    ~SelectScope() { SelectObject(dc_, previous_); }
    SelectScope(const SelectScope&) = delete;
    SelectScope& operator=(const SelectScope&) = delete;

private:
    HDC dc_;
    HGDIOBJ previous_;
};

// Windows 11 と Windows 10 の標準アイコンフォント。どちらもなければ空
inline const wchar_t* IconFontName()
{
    const UniqueMemoryDc dc(CreateCompatibleDC(nullptr));
    for (const wchar_t* name : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}) {
        LOGFONTW font{};
        font.lfCharSet = DEFAULT_CHARSET;
        wcscpy_s(font.lfFaceName, name);
        bool found = false;
        EnumFontFamiliesExW(dc.Get(), &font, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM result) {
            *reinterpret_cast<bool*>(result) = true;
            return 0;
        }, reinterpret_cast<LPARAM>(&found), 0);
        if (found) return name;
    }
    return L"";
}

} // namespace iv
