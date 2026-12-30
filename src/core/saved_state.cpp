#include "core/saved_state.h"

#include <charconv>
#include <optional>

namespace iv {

namespace {

constexpr std::string_view kHeader = "ImageViewer-state ";
constexpr unsigned kVersion = 1;

void AppendEscaped(std::string& out, std::string_view value)
{
    for (const char c : value) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
}

std::optional<std::string> Unescape(std::string_view value)
{
    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] != '\\') {
            out += value[i];
            continue;
        }
        if (++i == value.size()) return std::nullopt;
        if (value[i] == '\\') out += '\\';
        else if (value[i] == 't') out += '\t';
        else if (value[i] == 'n') out += '\n';
        else return std::nullopt;
    }
    return out;
}

template <class T>
std::optional<T> ParseNumber(std::string_view text)
{
    T value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

// 改行で終わる1行を取り出す。改行がなければ、途切れている
std::optional<std::string_view> TakeLine(std::string_view& text)
{
    const size_t end = text.find('\n');
    if (end == std::string_view::npos) return std::nullopt;
    const std::string_view line = text.substr(0, end);
    text.remove_prefix(end + 1);
    return line;
}

bool TakePrefix(std::string_view& line, std::string_view prefix)
{
    if (!line.starts_with(prefix)) return false;
    line.remove_prefix(prefix.size());
    return true;
}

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
