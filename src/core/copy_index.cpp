#include "core/copy_index.h"

#include "core/text_lines.h"

#include <array>

namespace iv {

namespace {

constexpr std::string_view kHeader = "ImageViewer-copies ";
constexpr unsigned kVersion = 1;

template <size_t N>
std::optional<std::array<std::string_view, N>> Split(std::string_view line)
{
    std::array<std::string_view, N> fields;
    for (size_t i = 0; i < N; ++i) {
        const size_t tab = line.find('\t');
        if ((tab == std::string_view::npos) != (i + 1 == N)) return std::nullopt;
        fields[i] = line.substr(0, tab);
        if (tab != std::string_view::npos) line.remove_prefix(tab + 1);
    }
    return fields;
}

bool ParsePage(std::string_view line, PageInfo& page)
{
    const auto fields = Split<4>(line);
    if (!fields) return false;
    const auto& [name, bytes, modified, cloud] = *fields;
    const auto text = Unescape(name);
    const auto size = ParseNumber<uint64_t>(bytes), time = ParseNumber<uint64_t>(modified);
    if (!text || text->empty() || !size || !time || (cloud != "0" && cloud != "1")) return false;
    page = {*text, *size, cloud == "1", *time};
    return true;
}

// PDF の各ページは、「scan.pdf|12」という名前の行にしてある。1つの PDF の行は、1ページ目から順に続く
bool ConnectPdfPages(std::vector<PageInfo>& pages)
{
    for (size_t i = 0; i < pages.size();) {
        const std::string file = pages[i].name.substr(0, pages[i].name.rfind('|'));
        if (file.size() == pages[i].name.size()) {
            ++i;
            continue;
        }
        const size_t first = i;
        for (; i < pages.size() && pages[i].name == file + "|" + std::to_string(i - first + 1); ++i) pages[i].pdfPage = static_cast<uint32_t>(i - first + 1);
        if (i == first || file.empty()) return false;
        for (size_t page = first; page < i; ++page) {
            pages[page].name = file;
            pages[page].pdfPages = static_cast<uint32_t>(i - first);
        }
    }
    return true;
}

bool ParseCopy(std::string_view line, CopyRecord& copy)
{
    const auto fields = Split<7>(line);
    if (!fields) return false;
    const auto text = Unescape((*fields)[1]);
    const auto number = ParseNumber<uint64_t>((*fields)[0]), bytes = ParseNumber<uint64_t>((*fields)[2]), modified = ParseNumber<uint64_t>((*fields)[3]),
               stored = ParseNumber<uint64_t>((*fields)[4]);
    const auto width = ParseNumber<uint32_t>((*fields)[5]), height = ParseNumber<uint32_t>((*fields)[6]);
    if (!text || text->empty() || !number || !bytes || !modified || !stored || !width || !height) return false;
    copy = {*number, *text, *bytes, *modified, *stored, {*width, *height}};
    return true;
}

} // namespace

std::string FormatCopy(const CopyRecord& copy)
{
    std::string line = "copy\t" + std::to_string(copy.number) + "\t";
    AppendEscaped(line, copy.name);
    for (const uint64_t value : {copy.bytes, copy.modified, copy.stored, uint64_t{copy.original.width}, uint64_t{copy.original.height}})
        line += "\t" + std::to_string(value);
    return line + "\n";
}

std::string FormatAccess(uint64_t accessed) { return "access\t" + std::to_string(accessed) + "\n"; }

std::string FormatIndex(const CopyIndex& index)
{
    std::string out(kHeader);
    out += std::to_string(kVersion) + "\npath\t";
    AppendEscaped(out, index.path);
    out += "\n" + FormatAccess(index.accessed);
    for (const PageInfo& page : index.pages) {
        out += "page\t";
        AppendEscaped(out, PagePosition(page));
        out += "\t" + std::to_string(page.bytes) + "\t" + std::to_string(page.modified) + (page.notDownloaded ? "\t1\n" : "\t0\n");
    }
    out += "pages\t" + std::to_string(index.pages.size()) + "\n";
    for (const CopyRecord& copy : index.copies) out += FormatCopy(copy);
    return out;
}

ParsedIndex ParseIndex(std::string_view text)
{
    auto line = TakeLine(text);
    if (!line || !TakePrefix(*line, kHeader)) return {};
    const auto version = ParseNumber<unsigned>(*line);
    if (!version || *version == 0) return {};
    if (*version > kVersion) return {StateStatus::Newer, {}};

    ParsedIndex result;
    CopyIndex& index = result.index;
    bool complete = false; // 一覧の終わりまで読めた
    while ((line = TakeLine(text))) {
        if (TakePrefix(*line, "path\t")) {
            auto path = Unescape(*line);
            if (!path) return {};
            index.path = std::move(*path);
        } else if (TakePrefix(*line, "access\t")) {
            const auto accessed = ParseNumber<uint64_t>(*line);
            if (!accessed) return {};
            index.accessed = *accessed;
        } else if (TakePrefix(*line, "page\t")) {
            PageInfo page;
            if (complete || !ParsePage(*line, page)) return {};
            index.pages.push_back(std::move(page));
        } else if (TakePrefix(*line, "pages\t")) {
            if (complete || ParseNumber<size_t>(*line) != index.pages.size()) return {};
            complete = true;
        } else if (TakePrefix(*line, "copy\t")) {
            CopyRecord copy;
            if (!complete || !ParseCopy(*line, copy)) return {};
            index.copies.push_back(std::move(copy));
        } else {
            return {};
        }
    }
    if (!complete || index.path.empty() || !ConnectPdfPages(index.pages)) return {};
    result.status = StateStatus::Ok;
    result.torn = !text.empty();
    return result;
}

} // namespace iv
