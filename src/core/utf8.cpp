#include "core/utf8.h"

#include <cstdint>

namespace iv {

namespace {
bool IsHigh(uint32_t c) { return c >= 0xD800 && c <= 0xDBFF; }
bool IsLow(uint32_t c) { return c >= 0xDC00 && c <= 0xDFFF; }
} // namespace

std::string ToUtf8(std::wstring_view text)
{
    std::string out;
    out.reserve(text.size());
    const auto put = [&out](uint32_t byte) { out.push_back(static_cast<char>(byte)); };
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t c = text[i];
        if (IsHigh(c) && i + 1 < text.size() && IsLow(text[i + 1]))
            c = 0x10000 + ((c - 0xD800) << 10) + (text[++i] - 0xDC00);
        if (c < 0x80) {
            put(c);
        } else if (c < 0x800) {
            put(0xC0 | (c >> 6));
            put(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            put(0xE0 | (c >> 12));
            put(0x80 | ((c >> 6) & 0x3F));
            put(0x80 | (c & 0x3F));
        } else {
            put(0xF0 | (c >> 18));
            put(0x80 | ((c >> 12) & 0x3F));
            put(0x80 | ((c >> 6) & 0x3F));
            put(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::wstring ToWide(std::string_view text)
{
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const auto lead = static_cast<uint8_t>(text[i]);
        size_t length = 0;
        uint32_t c = 0, smallest = 0;
        if (lead < 0x80) { length = 1; c = lead; }
        else if ((lead & 0xE0) == 0xC0) { length = 2; c = lead & 0x1Fu; smallest = 0x80; }
        else if ((lead & 0xF0) == 0xE0) { length = 3; c = lead & 0x0Fu; smallest = 0x800; }
        else if ((lead & 0xF8) == 0xF0) { length = 4; c = lead & 0x07u; smallest = 0x10000; }

        bool valid = length != 0 && i + length <= text.size();
        for (size_t k = 1; valid && k < length; ++k) {
            const auto next = static_cast<uint8_t>(text[i + k]);
            valid = (next & 0xC0) == 0x80;
            c = (c << 6) | (next & 0x3Fu);
        }
        if (!valid || c < smallest || c > 0x10FFFF) {
            out.push_back(L'\uFFFD');
            ++i;
            continue;
        }
        if (c >= 0x10000) {
            out.push_back(static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00 + ((c - 0x10000) & 0x3FF)));
        } else {
            out.push_back(static_cast<wchar_t>(c));
        }
        i += length;
    }
    return out;
}

} // namespace iv
