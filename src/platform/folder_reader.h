#pragma once

#include "core/load_error.h"
#include "core/page_list.h"

#include <stop_token>
#include <string>
#include <vector>

namespace iv {

// 260 文字を超えるパスも扱えるよう、\\?\ を付けた絶対パスにする。
std::wstring ExtendedPath(const std::wstring& path);
std::wstring JoinPath(const std::wstring& folder, const std::wstring& name);

// 対象の画像を自然順で返す。失敗したら LoadFailure を投げる。
std::vector<PageInfo> ReadFolder(const std::wstring& path, const std::stop_token& stop);

} // namespace iv
