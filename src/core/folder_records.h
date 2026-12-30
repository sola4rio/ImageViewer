#pragma once

#include "core/library.h"
#include "core/saved_state.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

// フォルダーごとの記録。一覧から外しても残す(docs/spec.md 5章)。
struct FolderRecord {
    std::string path;       // UTF-8
    uint64_t viewedAt = 0;  // 最後に見た日時。1970年からの秒(UTC)。0 なら見ていない
    std::string lastViewed; // 最後に見たファイルの名前
    bool operator==(const FolderRecord&) const = default;
};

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
    // 保存していた記録を加える。同じフォルダーは、新しいほうを残す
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
