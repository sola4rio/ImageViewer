#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

struct FileEntry {
    std::string name; // UTF-8
    bool directory = false;
};

// 負: a が先、0: 同じ、正: b が先
using CompareNames = std::function<int(std::string_view a, std::string_view b)>;

// 対象の画像だけを残し、名前の昇順に並べる。
std::vector<std::string> BuildPageList(std::vector<FileEntry> files, const CompareNames& compare);

} // namespace iv
