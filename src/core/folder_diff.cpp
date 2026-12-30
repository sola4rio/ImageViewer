#include "core/folder_diff.h"

#include <string_view>
#include <unordered_map>

namespace iv {

FolderDiff CompareFolders(const std::vector<PageInfo>& before, const std::vector<PageInfo>& after)
{
    std::unordered_map<std::string_view, size_t> known;
    known.reserve(before.size());
    for (size_t i = 0; i < before.size(); ++i) known.emplace(before[i].name, i);

    FolderDiff diff;
    diff.previous.assign(after.size(), FolderDiff::kNone);
    diff.same = before.size() == after.size();
    for (size_t i = 0; i < after.size(); ++i) {
        const auto it = known.find(after[i].name);
        if (it != known.end() && before[it->second].bytes == after[i].bytes && before[it->second].modified == after[i].modified)
            diff.previous[i] = it->second;
        diff.same = diff.same && diff.previous[i] == i && before[i].notDownloaded == after[i].notDownloaded;
    }
    return diff;
}

} // namespace iv
