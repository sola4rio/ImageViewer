#include "core/page_list.h"

#include "core/image_format.h"

#include <algorithm>

namespace iv {

std::vector<std::string> BuildPageList(std::vector<FileEntry> files, const CompareNames& compare)
{
    std::vector<std::string> pages;
    for (FileEntry& file : files)
        if (!file.directory && IsSupportedImage(file.name)) pages.push_back(std::move(file.name));

    // 比較方法は OS が決めるため、大小関係の矛盾がないとは限らない。
    // std::sort は矛盾があると範囲外を読みうるので、マージによる stable_sort を使う。
    std::ranges::stable_sort(pages, [&compare](const std::string& a, const std::string& b) {
        const int order = compare(a, b);
        return order != 0 ? order < 0 : a < b;
    });
    return pages;
}

} // namespace iv
