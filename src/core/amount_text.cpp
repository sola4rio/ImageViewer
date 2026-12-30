#include "core/amount_text.h"

namespace iv {

std::string FormatCount(uint64_t count)
{
    std::string text = std::to_string(count);
    for (size_t at = text.size(); at > 3;) text.insert(at -= 3, 1, ',');
    return text;
}

std::string FormatBytes(uint64_t bytes)
{
    constexpr uint64_t kMb = 1ull << 20;
    const uint64_t mb = bytes / kMb + (bytes % kMb ? 1 : 0);
    if (mb < 1024) return std::to_string(mb) + " MB";
    const uint64_t tenths = mb / 1024 * 10 + mb % 1024 * 10 / 1024;
    return FormatCount(tenths / 10) + "." + std::to_string(tenths % 10) + " GB";
}

} // namespace iv
