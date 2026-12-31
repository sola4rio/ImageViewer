#include "core/log_text.h"

#include <algorithm>
#include <cstdio>

namespace iv {

namespace {

constexpr std::string_view kPattern = "ImageViewer-########-######-###.log"; // # は数字
constexpr size_t kMaxText = 4000;

} // namespace

std::string LogLine(const LogTime& time, uint32_t thread, std::string_view text)
{
    char head[80];
    snprintf(head, sizeof head, "%04d-%02d-%02d %02d:%02d:%02d.%03d [%u] ", time.year, time.month, time.day, time.hour, time.minute, time.second, time.millisecond, thread);
    const bool cut = text.size() > kMaxText;
    if (cut) {
        size_t end = kMaxText;
        while (end > 0 && (static_cast<uint8_t>(text[end]) & 0xC0) == 0x80) --end; // UTF-8 の文字の途中で切らない
        text = text.substr(0, end);
    }
    std::string line = head;
    line.reserve(line.size() + text.size() + 4);
    for (const char c : text) line += static_cast<uint8_t>(c) < 0x20 || c == 0x7F ? '?' : c;
    if (cut) line += "...";
    return line += '\n';
}

std::string OneLine(std::string_view text)
{
    while (text.ends_with('\n')) text.remove_suffix(1);
    std::string line;
    line.reserve(text.size() * 2);
    for (const char c : text) {
        if (c == '\n') line += "; ";
        else line += c == '\t' ? '=' : c;
    }
    return line;
}

std::string LogFileName(const LogTime& time, int part)
{
    char name[80];
    snprintf(name, sizeof name, "ImageViewer-%04d%02d%02d-%02d%02d%02d-%03d.log", time.year, time.month, time.day, time.hour, time.minute, time.second, part);
    return name;
}

int NextLogPart(const std::vector<std::string>& names, const LogTime& time)
{
    const std::string first = LogFileName(time, 0);
    const size_t digits = first.size() - 7; // 「000.log」の手前まで
    int last = 0;
    for (const std::string& name : names)
        if (IsLogFileName(name) && name.compare(0, digits, first, 0, digits) == 0) last = std::max(last, std::stoi(name.substr(digits, 3)));
    return last + 1;
}

bool IsLogFileName(std::string_view name)
{
    return std::ranges::equal(name, kPattern, [](char c, char expected) { return expected == '#' ? c >= '0' && c <= '9' : c == expected; });
}

std::vector<std::string> OldLogs(std::vector<std::string> names, std::string_view current, size_t keep)
{
    std::erase_if(names, [&](const std::string& name) { return name == current || !IsLogFileName(name); });
    std::ranges::sort(names);
    names.resize(names.size() - std::min(names.size(), std::max<size_t>(keep, 1) - 1));
    return names;
}

} // namespace iv
