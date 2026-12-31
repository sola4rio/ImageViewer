#pragma once

#include "core/library.h"
#include "core/page_list.h"
#include "core/rating.h"
#include "core/saved_state.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

// 削除の印を付けた画像と、そのときの大きさと更新日時(docs/behavior.md 10章)
struct FileMark {
    std::string name; // UTF-8
    uint64_t bytes = 0;
    uint64_t modified = 0;
    bool operator==(const FileMark&) const = default;
};

// フォルダーごとの記録。一覧から外しても残す(docs/spec.md 5章)。
struct FolderRecord {
    std::string path;       // UTF-8
    uint64_t viewedAt = 0;  // 最後に見た日時。1970年からの秒(UTC)。0 なら見ていない
    std::string lastViewed; // 最後に見た位置(PagePosition)
    bool stretch = false;   // 小さい画像を引き伸ばす
    int rating = 0;         // 評価(1〜5)。0 なら付けていない
    std::vector<FileMark> marks; // 削除の印。名前の順
    // 利用者が決めたことがある。履歴から消しても、これは残す
    bool HasChoices() const { return stretch || rating || !marks.empty(); }
    bool operator==(const FolderRecord&) const = default;
};

// 保存日数を過ぎたか。PC の時計を戻したときに消さないよう、now より後の日時は過ぎていないものとする
constexpr bool Expired(uint64_t viewedAt, uint64_t now, uint64_t days) { return viewedAt < now && now - viewedAt > days * 86400; }

class FolderRecords {
public:
    explicit FolderRecords(PathKeyFunction pathKey) : pathKey_(std::move(pathKey)) {}

    // key は、書き方をそろえたパス。なければ null
    const FolderRecord* Find(const std::string& key) const;
    uint64_t ViewedAt(const std::string& key) const
    {
        const FolderRecord* record = Find(key);
        return record ? record->viewedAt : 0;
    }
    void SetViewed(std::string_view path, uint64_t at, std::string lastViewed);
    bool Stretch(const std::string& key) const
    {
        const FolderRecord* record = Find(key);
        return record && record->stretch;
    }
    void SetStretch(std::string_view path, bool stretch);
    int Rating(const std::string& key) const
    {
        const FolderRecord* record = Find(key);
        return record ? record->rating : 0;
    }
    void SetRating(std::string_view path, int rating);
    // 削除の印
    const std::vector<FileMark>& Marks(const std::string& key) const;
    bool Marked(const std::string& key, std::string_view name) const;
    // 印を付けるか、付いていれば外す。付けたら true
    bool ToggleMark(std::string_view path, FileMark mark);
    void RemoveMarks(const std::string& key, const std::vector<std::string>& names);
    // すべての印を外し、外した数を返す
    size_t ClearMarks(const std::string& key);
    // pages にないファイルの印を外し、外した数を返す
    size_t KeepMarks(const std::string& key, const std::vector<PageInfo>& pages);
    // 評価を付けたもの。一覧になくても含む
    std::vector<FolderRecord> Rated() const;
    // 履歴。保存日数を過ぎていないものを、新しい順に返す
    std::vector<FolderRecord> History(uint64_t now, uint64_t days) const;
    // 最後に見た位置だけを消す
    void ResetPosition(const std::string& key);
    // 最終閲覧日時と、最後に見た位置を消す
    void Remove(const std::string& key);
    void Clear();
    // 保存日数を過ぎた記録を Remove し、件数を返す。keep が true のもの(一覧にあるフォルダー)は残す
    size_t RemoveExpired(uint64_t now, uint64_t days, const std::function<bool(const std::string& key)>& keep);
    // 保存していた記録を加える。同じフォルダーは、日時の新しいほうを残す
    void Merge(std::vector<FolderRecord> saved);

    size_t Count() const { return records_.size(); }
    std::vector<FolderRecord> All() const;

private:
    PathKeyFunction pathKey_;
    std::map<std::string, FolderRecord> records_;
};

struct ParsedRecords {
    StateStatus status = StateStatus::Damaged;
    std::vector<FolderRecord> records; // Damaged でも、読めた行は入れる
};

// 書き方は saved_state.h と同じ。項目を足すときは、版の番号を上げる。
std::string FormatRecords(const std::vector<FolderRecord>& records);
ParsedRecords ParseRecords(std::string_view text);

} // namespace iv
