#pragma once

#include "core/folder_records.h"
#include "core/load_error.h"
#include "core/page_list.h"

#include <cstdint>
#include <string>
#include <vector>

namespace iv {

// 印を付けた画像の削除(docs/behavior.md 10章)
enum class DeleteMethod { Recycle, Permanent };

// 1つのフォルダーで、消すもの。確認画面を出す前に、保存場所を確かめて作る
struct DeletionPlan {
    LoadError error = LoadError::None; // 確かめられなければ、その理由。ほかは空になる
    DeleteMethod method = DeleteMethod::Permanent;
    bool cloud = false; // クラウドと同期している。ほかの機器からも消える
    int readConcurrency = 1;
    PageList pages; // 確かめたときの、フォルダーのすべてのページ
    std::vector<FileMark> targets;
    std::vector<std::string> changed; // 印を付けた後に変わった。消さずに印を外す
    std::vector<std::string> missing; // もうない
};

// 印のうち、付けたときのままのファイルだけを targets にする
DeletionPlan SelectTargets(PageList pages, const std::vector<FileMark>& marks);

struct DeletionResult {
    std::vector<std::string> deleted, changed, missing;
    size_t failed = 0; // 印を残したもの
    LoadError reason = LoadError::None; // 最初の失敗の理由
    bool stopped = false;
};

// 確認画面に示すこと
struct DeletionSummary {
    size_t recycled = 0, permanent = 0;
    uint64_t bytes = 0;
    size_t changed = 0;
    size_t unreachable = 0; // 確かめられなかったフォルダー
    LoadError error = LoadError::None; // その最初の理由
    bool cloud = false;
    size_t Count() const { return recycled + permanent; }
    bool operator==(const DeletionSummary&) const = default;
};
DeletionSummary Summarize(const std::vector<DeletionPlan>& plans);

// names を除いたページ
std::vector<PageInfo> WithoutPages(const std::vector<PageInfo>& pages, const std::vector<std::string>& names);
// index のページを含む names を除いた後に、表示するページの名前。次がなければ前。1つも残らなければ空
std::string PageAfterRemoval(const std::vector<PageInfo>& pages, size_t index, const std::vector<std::string>& names);

} // namespace iv
