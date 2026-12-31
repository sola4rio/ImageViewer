#pragma once

#include "core/folder_records.h"

#include <string>
#include <vector>

namespace iv {

// 評価の一覧を、表計算ソフトで開ける CSV にする(docs/behavior.md 5.6)。並びは変えない
std::string FormatRatingCsv(const std::vector<FolderRecord>& records);

} // namespace iv
