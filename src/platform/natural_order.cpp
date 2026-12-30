#include "platform/natural_order.h"

#include "core/utf8.h"

#include <windows.h>

#include <shlwapi.h>

namespace iv {

int CompareNatural(std::string_view a, std::string_view b)
{
    return StrCmpLogicalW(ToWide(a).c_str(), ToWide(b).c_str());
}

} // namespace iv
