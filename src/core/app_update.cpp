#include "core/app_update.h"

#include <charconv>

namespace iv {

std::optional<AppVersion> ParseVersion(std::string_view text)
{
    AppVersion version;
    size_t count = 0;
    const char* at = text.data();
    const char* const end = at + text.size();
    while (count < version.parts.size()) {
        const auto [next, error] = std::from_chars(at, end, version.parts[count]);
        if (error != std::errc()) return std::nullopt; // 数字でないか、65535 を超える
        ++count;
        if (next == end) return count >= 3 ? std::optional(version) : std::nullopt;
        if (*next != '.') return std::nullopt;
        at = next + 1;
    }
    return std::nullopt; // 5つ以上ある
}

std::string FormatVersion(const AppVersion& version)
{
    std::string text;
    for (size_t i = 0; i < (version.parts[3] ? 4u : 3u); ++i) text += (i ? "." : "") + std::to_string(version.parts[i]);
    return text;
}

UpdateState AfterCheck(UpdateState state, const AppVersion& current, const std::optional<AppVersion>& found)
{
    state.status = !found ? UpdateStatus::Unreachable : *found > current ? UpdateStatus::Available : UpdateStatus::Latest;
    state.latest = state.status == UpdateStatus::Available ? *found : AppVersion{};
    return state;
}

} // namespace iv
