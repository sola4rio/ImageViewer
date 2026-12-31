#pragma once

#include "core/folder_diff.h"
#include "core/folder_order.h"
#include "core/layout.h"
#include "core/load_error.h"
#include "core/page_list.h"
#include "core/preload_plan.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

enum class FolderStatus { Reading, Ready, Failed };

struct FolderEntry {
    uint64_t id = 0;  // 並べ替えても変わらず、使い回さない
    std::string path; // UTF-8
    std::string lastViewed; // 最後に見た位置(PagePosition)。まだ見ていなければ空
    FolderStatus status = FolderStatus::Reading;
    LoadError error = LoadError::None;
    PageList pages; // Ready 以外では null。Ready で error があれば、確認に失敗し、前の内容を残している
    bool fromCopy = false; // pages は手元の複製の記録で、保存場所ではまだ確かめていない
    std::string key; // 同じフォルダーかを比べるための、書き方をそろえたパス
    size_t manual = 0; // 手動の順での位置
};

// パスの書き方の違い(大文字と小文字など)をそろえる。
using PathKeyFunction = std::function<std::string(std::string_view path)>;

// 登録したフォルダーの一覧。先読みの計画に渡す情報も、同じ並びで持つ。
class Library {
public:
    Library(PathKeyFunction pathKey, CompareNames compare);

    size_t Count() const { return entries_.size(); }
    // 見えている件数。絞り込みで隠したものは、その後ろに並ぶ
    size_t Shown() const { return shown_; }
    const FolderEntry& At(size_t index) const { return entries_[index]; }
    std::optional<size_t> IndexOf(uint64_t id) const;
    std::optional<size_t> Find(std::string_view path) const;

    // 見えているものの末尾に加える。登録済みなら、その位置を返す
    size_t Add(std::string path, std::string lastViewed = {});
    // before の前に移す(Count() なら末尾)。戻り値は移した後の位置。手動の順でないか、隠したものがあるときは動かさない
    size_t Move(size_t from, size_t before) { return Move(std::vector{from}, before); }
    // まとめて移す。今の並びの順を保って1か所に集める。戻り値は、移した後の先頭の位置。indices は昇順で、1件以上
    size_t Move(const std::vector<size_t>& indices, size_t before);
    void Remove(size_t index) { Remove(std::vector{index}); }
    void Remove(const std::vector<size_t>& indices); // 昇順
    // 並べ直す。最終閲覧日の順では、見ていない(0 の)フォルダーを末尾に置く。同じ日時なら手動の順。shown が false のものは隠す
    void Arrange(FolderOrder order, const std::function<uint64_t(const FolderEntry&)>& viewedAt,
                 const std::function<bool(const FolderEntry&)>& shown = [](const FolderEntry&) { return true; });
    // 手動の順に並べた、今の位置
    std::vector<size_t> ManualOrder() const;

    void SetReading(size_t index);
    void SetPages(size_t index, PageList pages);
    void SetError(size_t index, LoadError error);
    // 内容を残したまま、確認の結果だけを変える
    void SetCheckResult(size_t index, LoadError error)
    {
        entries_[index].error = error;
        if (error == LoadError::None) entries_[index].fromCopy = false;
    }
    // SetPages の後に呼ぶ。次に確認できるまで有効
    void SetFromCopy(size_t index) { entries_[index].fromCopy = true; }
    // 中身の変わっていないページの情報を引き継いで、ページを差し替える。diff は今のページとの違い
    void UpdatePages(size_t index, PageList pages, const FolderDiff& diff);
    void SetLastViewed(size_t index, std::string position);
    // 最後に見たページ。なくなっていれば次のページ、それもなければ最初
    size_t Representative(size_t index) const { return plans_[index].representative; }

    // 画像を表示する広さ。展開後の大きさの見積もりに使う
    void SetArea(Size area);
    // 画像の元の大きさ
    void SetSource(size_t index, size_t page, Size source);
    const std::vector<PlanFolder>& Plans() const { return plans_; }

private:
    // order の順に並べる。order にないものは除く
    void Reorder(const std::vector<size_t>& order);
    void Clear(size_t index);
    void UpdateRepresentative(size_t index);

    PathKeyFunction pathKey_;
    CompareNames compare_;
    // 3つとも同じ並び
    std::vector<FolderEntry> entries_;
    std::vector<PlanFolder> plans_;
    std::vector<std::vector<Size>> sources_;
    Size area_;
    size_t shown_ = 0;
    uint64_t lastId_ = 0;
    FolderOrder order_ = FolderOrder::Manual;
};

} // namespace iv
