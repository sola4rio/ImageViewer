#include "core/settings.h"

#include "core/text_lines.h"

#include <algorithm>

namespace iv {

namespace {

constexpr std::string_view kHeader = "ImageViewer-settings ";
constexpr unsigned kVersion = 1;
constexpr uint64_t kSmallestMemoryMb = 512;

void AppendLine(std::string& out, std::string_view name, std::string_view value)
{
    out += name;
    out += '\t';
    AppendEscaped(out, value);
    out += '\n';
}

} // namespace

Range MemoryMbRange(uint64_t installed) { return {kSmallestMemoryMb, std::max(kSmallestMemoryMb, installed / 2 >> 20)}; }

Size ShrinkArea(const Settings& settings) { return settings.shrinkSize.width ? settings.shrinkSize : Size{1920, 1080}; }

std::vector<ShrinkChoice> ShrinkChoices(const std::vector<Size>& monitors)
{
    std::vector<ShrinkChoice> choices;
    const auto add = [&choices](Size size, bool monitor) {
        if (size.width && size.height && std::ranges::find(choices, size, &ShrinkChoice::size) == choices.end()) choices.push_back({size, monitor});
    };
    for (const Size& size : monitors) add(size, true);
    std::ranges::stable_sort(choices, std::ranges::greater(), [](const ShrinkChoice& choice) { return uint64_t{choice.size.width} * choice.size.height; });
    for (const Size& size : {Size{1920, 1080}, Size{2560, 1440}, Size{3840, 2160}}) add(size, false);
    return choices;
}

size_t SliderScale::Last() const
{
    if (range.max <= range.min) return 0;
    return static_cast<size_t>((range.max - 1) / step - range.min / step) + 1; // 間にある倍数の数に、右端を加える
}

uint64_t SliderScale::ValueAt(size_t position) const
{
    if (position == 0) return range.min;
    return position >= Last() ? range.max : (range.min / step + position) * step;
}

size_t SliderScale::PositionOf(uint64_t value) const
{
    if (value >= range.max) return Last();
    if (value <= range.min) return 0;
    const size_t below = static_cast<size_t>(value / step - range.min / step); // value 以下で、一番大きいもの
    return below < Last() && ValueAt(below + 1) - value < value - ValueAt(below) ? below + 1 : below;
}

std::optional<uint64_t> ParseAmount(std::string_view text, Range range)
{
    while (text.starts_with(' ')) text.remove_prefix(1);
    while (text.ends_with(' ')) text.remove_suffix(1);
    const auto value = ParseNumber<uint64_t>(text);
    return value && range.Contains(*value) ? value : std::nullopt;
}

std::string FormatSettings(const Settings& settings)
{
    std::string out(kHeader);
    out += std::to_string(kVersion) + '\n';
    AppendLine(out, "memory-mb", std::to_string(settings.memoryMb));
    AppendLine(out, "copy", settings.copy ? "1" : "0");
    AppendLine(out, "copy-folder", settings.copyFolder);
    AppendLine(out, "copy-gb", std::to_string(settings.copyGb));
    AppendLine(out, "copy-days", std::to_string(settings.copyDays));
    AppendLine(out, "keep-rating", std::to_string(settings.keepRating));
    AppendLine(out, "shrink", settings.shrink ? "1" : "0");
    for (const std::string& folder : settings.oldFolders) AppendLine(out, "old-folder", folder);
    AppendLine(out, "order", settings.order == FolderOrder::Newest ? "newest" : settings.order == FolderOrder::Oldest ? "oldest" : "manual");
    AppendLine(out, "history-days", std::to_string(settings.historyDays));
    AppendLine(out, "log-mb", std::to_string(settings.logMb));
    AppendLine(out, "log-files", std::to_string(settings.logFiles));
    if (settings.shrinkSize.width) out += "shrink-size\t" + std::to_string(settings.shrinkSize.width) + '\t' + std::to_string(settings.shrinkSize.height) + '\n';
    if (!settings.openFolder.empty()) AppendLine(out, "open-folder", settings.openFolder);
    out += "end\n";
    return out;
}

ParsedSettings ParseSettings(std::string_view text)
{
    auto line = TakeLine(text);
    if (!line || !TakePrefix(*line, kHeader)) return {};
    const auto version = ParseNumber<unsigned>(*line);
    if (!version || *version == 0) return {};
    if (*version > kVersion) return {StateStatus::Newer, {}};

    ParsedSettings result;
    Settings& settings = result.settings;
    bool ok = true;
    const auto number = [&ok](std::string_view value) {
        const auto parsed = ParseNumber<uint64_t>(value);
        ok &= parsed.has_value();
        return parsed.value_or(0);
    };
    const auto string = [&ok](std::string_view value) {
        auto parsed = Unescape(value);
        ok &= parsed.has_value();
        return std::move(parsed).value_or(std::string());
    };
    while (ok && (line = TakeLine(text))) {
        if (*line == "end") {
            if (text.empty()) result.status = StateStatus::Ok;
            return result;
        }
        if (TakePrefix(*line, "memory-mb\t")) settings.memoryMb = number(*line); // 範囲は PC で変わるので、使うときに収める
        else if (TakePrefix(*line, "copy\t")) settings.copy = number(*line) != 0;
        else if (TakePrefix(*line, "copy-folder\t")) settings.copyFolder = string(*line);
        else if (TakePrefix(*line, "copy-gb\t")) settings.copyGb = std::clamp(number(*line), kCopyGbRange.min, kCopyGbRange.max);
        else if (TakePrefix(*line, "copy-days\t")) settings.copyDays = std::clamp(number(*line), kCopyDaysRange.min, kCopyDaysRange.max);
        else if (TakePrefix(*line, "keep-rating\t")) settings.keepRating = static_cast<int>(std::min<uint64_t>(number(*line), 5));
        else if (TakePrefix(*line, "shrink\t")) settings.shrink = number(*line) != 0;
        else if (TakePrefix(*line, "shrink-size\t")) {
            const size_t tab = line->find('\t');
            ok &= tab != std::string_view::npos;
            const auto side = [&](std::string_view value) { return static_cast<uint32_t>(std::clamp(number(value), kShrinkSideRange.min, kShrinkSideRange.max)); };
            if (ok) settings.shrinkSize = {side(line->substr(0, tab)), side(line->substr(tab + 1))};
        }
        else if (TakePrefix(*line, "order\t")) settings.order = *line == "newest" ? FolderOrder::Newest : *line == "oldest" ? FolderOrder::Oldest : FolderOrder::Manual;
        else if (TakePrefix(*line, "history-days\t")) settings.historyDays = std::clamp(number(*line), kHistoryDaysRange.min, kHistoryDaysRange.max);
        else if (TakePrefix(*line, "log-mb\t")) settings.logMb = std::clamp(number(*line), kLogMbRange.min, kLogMbRange.max);
        else if (TakePrefix(*line, "log-files\t")) settings.logFiles = std::clamp(number(*line), kLogFilesRange.min, kLogFilesRange.max);
        else if (TakePrefix(*line, "old-folder\t")) settings.oldFolders.push_back(string(*line));
        else if (TakePrefix(*line, "open-folder\t")) settings.openFolder = string(*line);
    }
    return {};
}

bool FoldersOverlap(std::string_view a, std::string_view b)
{
    if (a.size() > b.size()) std::swap(a, b);
    return !a.empty() && b.starts_with(a) && (a.size() == b.size() || a.ends_with('\\') || b[a.size()] == '\\');
}

std::string NextOpenFolder(std::string_view picked)
{
    while (picked.ends_with('\\')) picked.remove_suffix(1);
    const size_t last = picked.rfind('\\');
    if (picked.starts_with("\\\\")) { // \\サーバー\共有 より上には、開ける場所がない
        const size_t share = picked.find('\\', 2);
        return std::string(share == std::string_view::npos || share == last ? picked : picked.substr(0, last));
    }
    const std::string_view parent = last == std::string_view::npos ? picked : picked.substr(0, last);
    return parent.ends_with(':') ? std::string(parent) + '\\' : std::string(parent); // C: だけでは、別の場所を指す
}

} // namespace iv
