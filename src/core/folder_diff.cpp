#include "core/folder_diff.h"

#include <string_view>
#include <unordered_map>

namespace iv {

FolderDiff CompareFolders(const std::vector<PageInfo>& before, const std::vector<PageInfo>& after)
{
    std::unordered_map<std::string_view, size_t> known; // PDF は、最初のページ
    known.reserve(before.size());
    for (size_t i = 0; i < before.size(); ++i) known.emplace(before[i].name, i);
    const auto unchanged = [](const PageInfo& a, const PageInfo& b) { return a.bytes == b.bytes && a.modified == b.modified && a.pdfPages == b.pdfPages && a.error == b.error; };

    FolderDiff diff;
    diff.previous.assign(after.size(), FolderDiff::kNone);
    diff.same = before.size() == after.size();
    for (size_t i = 0; i < after.size(); ++i) {
        const auto it = known.find(after[i].name);
        if (it != known.end() && unchanged(before[it->second], after[i])) diff.previous[i] = it->second + (i - FirstOfFile(after[i], i));
        diff.same = diff.same && diff.previous[i] == i && before[i].notDownloaded == after[i].notDownloaded;
    }
    return diff;
}

} // namespace iv
