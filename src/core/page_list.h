#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

struct FileEntry {
    std::string name; // UTF-8
    bool directory = false;
    uint64_t bytes = 0;
    bool notDownloaded = false; // クラウド同期の、まだ手元にないファイル
    uint64_t modified = 0;      // 更新日時。違いを調べるためだけに使う
    bool link = false;          // シンボリックリンクなど。削除の対象にしない
};

struct PageInfo {
    std::string name; // UTF-8
    uint64_t bytes = 0;
    bool notDownloaded = false;
    uint64_t modified = 0;
    bool link = false;
};

// 件数が多いので、作った後は変更せずに共有する。
using PageList = std::shared_ptr<const std::vector<PageInfo>>;

// 負: a が先、0: 同じ、正: b が先
using CompareNames = std::function<int(std::string_view a, std::string_view b)>;

// 対象の画像だけを残し、名前の昇順に並べる。
std::vector<PageInfo> BuildPageList(std::vector<FileEntry> files, const CompareNames& compare);

} // namespace iv
