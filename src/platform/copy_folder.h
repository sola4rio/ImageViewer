#pragma once

#include <string>
#include <vector>

namespace iv {

enum class FolderProblem {
    None,
    Invalid,     // ドライブから始まるパスではない
    Network,     // ネットワーク上の場所
    Overlap,     // 開いているフォルダーと重なる
    NotWritable, // 作れないか、書き込めない
};

// 複製の保存先に使えるかを確かめる。なければ作る。応答を待つことがあるので、UI スレッドから呼ばない。
// opened は、一覧にあるフォルダー。PathKey の形で渡す
FolderProblem CheckCopyFolder(const std::wstring& path, const std::vector<std::string>& opened);

} // namespace iv
