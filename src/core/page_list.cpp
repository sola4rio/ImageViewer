#include "core/page_list.h"

#include "core/image_format.h"

#include <algorithm>
#include <charconv>

namespace iv {

std::vector<PageInfo> BuildPageList(std::vector<FileEntry> files, const CompareNames& compare)
{
    std::erase_if(files, [](const FileEntry& file) { return file.directory || !(IsSupportedImage(file.name) || IsPdf(file.name)); });

    // 比較方法は OS が決めるため、大小関係の矛盾がないとは限らない。
    // std::sort は矛盾があると範囲外を読みうるので、マージによる stable_sort を使う。
    std::ranges::stable_sort(files, [&compare](const FileEntry& a, const FileEntry& b) {
        const int order = compare(a.name, b.name);
        return order != 0 ? order < 0 : a.name < b.name;
    });
    std::vector<PageInfo> pages;
    pages.reserve(files.size());
    for (FileEntry& file : files) {
        const uint32_t count = IsPdf(file.name) ? std::max(1u, file.pdfPages) : 0;
        PageInfo page{std::move(file.name), file.bytes, file.notDownloaded, file.modified, file.link, 0, count, file.error, file.direct};
        for (page.pdfPage = 1; page.pdfPage < count; ++page.pdfPage) pages.push_back(page);
        page.pdfPage = count; // 画像なら 0
        pages.push_back(std::move(page));
    }
    return pages;
}

std::string PagePosition(const PageInfo& page) { return page.pdfPage ? page.name + "|" + std::to_string(page.pdfPage) : page.name; }

size_t FindPosition(const std::vector<PageInfo>& pages, std::string_view position, const CompareNames& compare)
{
    const size_t bar = position.rfind('|');
    const std::string_view name = position.substr(0, bar);
    uint32_t number = 0;
    if (bar != std::string_view::npos) std::from_chars(position.data() + bar + 1, position.data() + position.size(), number);

    auto it = std::ranges::find(pages, name, &PageInfo::name);
    if (it != pages.end() && it->pdfPage && number > 1 && it->error == LoadError::None) { // 開けない間は、その理由を示すページに留まる
        if (number <= it->pdfPages) it += number - 1;
        else it = it + it->pdfPages; // ページが減った。次のファイルへ
    } else if (it == pages.end()) {
        it = std::ranges::find_if(pages, [&](const PageInfo& p) { return compare(p.name, name) > 0; });
    }
    return it == pages.end() ? 0 : static_cast<size_t>(it - pages.begin());
}

} // namespace iv
