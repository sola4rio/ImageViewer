#include "core/saved_state.h"

#include "core/text_lines.h"

namespace iv {

namespace {

constexpr std::string_view kHeader = "ImageViewer-state ";
constexpr unsigned kVersion = 1;

} // namespace

std::string FormatState(const SavedState& state)
{
    std::string out(kHeader);
    out += std::to_string(kVersion) + "\ncurrent\t" + std::to_string(state.current) + "\n";
    for (const SavedFolder& folder : state.folders) {
        out += "folder\t";
        AppendEscaped(out, folder.path);
        out += '\t';
        AppendEscaped(out, folder.lastViewed);
        out += '\n';
    }
    out += "end\t" + std::to_string(state.folders.size()) + "\n";
    return out;
}

ParsedState ParseState(std::string_view text)
{
    auto line = TakeLine(text);
    if (!line || !TakePrefix(*line, kHeader)) return {};
    const auto version = ParseNumber<unsigned>(*line);
    if (!version || *version == 0) return {};
    if (*version > kVersion) return {StateStatus::Newer, {}};

    ParsedState result;
    while ((line = TakeLine(text))) {
        if (TakePrefix(*line, "current\t")) {
            const auto current = ParseNumber<size_t>(*line);
            if (!current) return {};
            result.state.current = *current;
        } else if (TakePrefix(*line, "folder\t")) {
            const size_t tab = line->find('\t');
            if (tab == std::string_view::npos) return {};
            auto path = Unescape(line->substr(0, tab)), last = Unescape(line->substr(tab + 1));
            if (!path || path->empty() || !last) return {};
            result.state.folders.push_back({std::move(*path), std::move(*last)});
        } else if (TakePrefix(*line, "end\t")) {
            if (ParseNumber<size_t>(*line) != result.state.folders.size() || !text.empty()) return {};
            if (result.state.current >= result.state.folders.size()) result.state.current = 0;
            result.status = StateStatus::Ok;
            return result;
        } else {
            return {};
        }
    }
    return {};
}

} // namespace iv
