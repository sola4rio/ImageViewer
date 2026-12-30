#pragma once

namespace iv {

// 一覧の並び順(docs/spec.md 4.3)
enum class FolderOrder {
    Manual, // 利用者が決めた順
    Newest, // 最終閲覧日の新しい順
    Oldest, // 最終閲覧日の古い順
};

} // namespace iv
