#pragma once

#include <charconv>
#include <optional>
#include <string>
#include <string_view>

// 保存するファイルの、1行1項目でタブ区切りの書き方
namespace iv {

inline void AppendEscaped(std::string& out, std::string_view value)
{
    for (const char c : value) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
}

inline std::optional<std::string> Unescape(std::string_view value)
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
inline std::optional<std::string_view> TakeLine(std::string_view& text)
{
    const size_t end = text.find('\n');
    if (end == std::string_view::npos) return std::nullopt;
    const std::string_view line = text.substr(0, end);
    text.remove_prefix(end + 1);
    return line;
}

inline bool TakePrefix(std::string_view& line, std::string_view prefix)
{
    if (!line.starts_with(prefix)) return false;
    line.remove_prefix(prefix.size());
    return true;
}

} // namespace iv
