#pragma once

#include "core/deletion.h"

#include <functional>
#include <stop_token>
#include <string>
#include <vector>

namespace iv {

// 保存場所を確かめて、消すものと消し方を決める。何も変えない。確かめられなければ、error に理由を入れる。
DeletionPlan PlanDeletion(const std::wstring& folder, const std::vector<FileMark>& marks, const std::stop_token& stop);

// folder の targets を1件ずつ消す。直前に大きさと更新日時を比べ、印を付けたときと違うものは消さない。
// ごみ箱へ移せなくても、完全な削除には切り替えない。advanced は、1件を終えるたびに呼ぶ。
DeletionResult DeleteFiles(const std::wstring& folder, const std::vector<FileMark>& targets, DeleteMethod method,
                           const std::function<void()>& advanced, const std::stop_token& stop);

} // namespace iv
