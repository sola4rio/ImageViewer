#pragma once

#include "core/page_list.h"

#include <cstdint>
#include <vector>

namespace iv {

// 前回のファイル一覧との違い(docs/behavior.md 8.4)
struct FolderDiff {
    static constexpr size_t kNone = SIZE_MAX;

    // 新しいページごとに、中身が変わっていない前回のページの番号。追加か更新されたものは kNone
    std::vector<size_t> previous;
    bool same = true; // 一覧も中身も変わっていない
};

// 名前、更新日時、サイズと、PDF ならページ数で比べる。
FolderDiff CompareFolders(const std::vector<PageInfo>& before, const std::vector<PageInfo>& after);

} // namespace iv
