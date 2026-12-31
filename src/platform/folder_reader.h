#pragma once

#include "core/load_error.h"
#include "core/page_list.h"

#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

// 260 文字を超えるパスも扱えるよう、\\?\ を付けた絶対パスにする。
std::wstring ExtendedPath(const std::wstring& path);
std::wstring JoinPath(const std::wstring& folder, const std::wstring& name);

// 対象の画像と、PDF の全ページを自然順で返す。失敗したら LoadFailure を投げる。UI スレッドで呼ばない。
std::vector<PageInfo> ReadFolder(const std::wstring& path, const std::stop_token& stop);
// known は前回の一覧。大きさと更新日時が同じ PDF は、開かずに、前回のページ数を使う
std::vector<PageInfo> ReadFolderAgain(const std::wstring& path, std::span<const PageInfo> known, const std::stop_token& stop);// 直下のサブフォルダーの名前を自然順で返す。隠しフォルダーは除く。
std::vector<std::wstring> ReadSubfolders(const std::wstring& path, const std::stop_token& stop);

// 今、開けるか。保存場所の応答を待つので、UI スレッドで呼ばない
bool FolderExists(const std::wstring& path);

// 同じフォルダーかを比べるために、大文字と小文字、末尾の \ の違いをそろえる。UTF-8
std::string PathKey(std::string_view path);
// 表示に使う、パスの最後の部分。ドライブの直下なら C:\ のまま
std::wstring FolderName(const std::wstring& path);

} // namespace iv
