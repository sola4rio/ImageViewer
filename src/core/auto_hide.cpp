#include "core/auto_hide.h"

namespace iv {

bool AutoHide::Update(bool inUse, TimePoint now)
{
    if (inUse) lastUsed_ = now;
    return lastUsed_ && now - *lastUsed_ < kDelay;
}

} // namespace iv
