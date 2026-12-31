#pragma once

#include "core/layout.h"
#include "core/page_list.h"
#include "core/saved_state.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

// 複製した1ファイル。number が複製先でのファイル名になる
struct CopyRecord {
    uint64_t number = 0;
    std::string name;      // 元のファイルの名前
    uint64_t bytes = 0;    // 元のファイルの大きさと更新日時
    uint64_t modified = 0;
    uint64_t stored = 0;   // 複製の大きさ
    Size original;         // 縮小版なら、元の画素数。そのままの複製なら 0
    Size shrunk;           // 縮小版の画素数。記録には書かない。まだ調べていなければ 0
    bool operator==(const CopyRecord&) const = default;
};

// 1フォルダー分の記録。前回のファイルの一覧も持つ
struct CopyIndex {
    std::string path;      // 元のフォルダー
    uint64_t accessed = 0; // 最後に見た日時(1970年からの秒)
    std::vector<PageInfo> pages;
    std::vector<CopyRecord> copies;
};

struct ParsedIndex {
    StateStatus status = StateStatus::Damaged;
    CopyIndex index;
    bool torn = false; // 末尾の行が途切れている。続きを書く前に、書き直すこと
};

// 先頭に全体を書き、その後の変化は行を足していく。足した行が途中で途切れても、それより前は使える。
std::string FormatIndex(const CopyIndex& index);
std::string FormatCopy(const CopyRecord& copy);
std::string FormatAccess(uint64_t accessed);
ParsedIndex ParseIndex(std::string_view text);

} // namespace iv
