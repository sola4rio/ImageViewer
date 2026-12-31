#pragma once

#include "core/load_error.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

// これより多い PDF は、開けないものとして扱う
inline constexpr uint32_t kMaxPdfPages = 100000;

struct FileEntry {
    std::string name; // UTF-8
    bool directory = false;
    uint64_t bytes = 0;
    bool notDownloaded = false; // クラウド同期の、まだ手元にないファイル
    uint64_t modified = 0;      // 更新日時。違いを調べるためだけに使う
    bool link = false;          // シンボリックリンクなど。削除の対象にしない
    uint32_t pdfPages = 0;      // PDF のページ数。開けなければ 0
    LoadError error = LoadError::None; // PDF を開けない理由
    bool direct = false;        // 中身をメモリに読まず、直接開いてよい PDF
};

struct PageInfo {
    std::string name; // UTF-8
    uint64_t bytes = 0;
    bool notDownloaded = false;
    uint64_t modified = 0;
    bool link = false;
    uint32_t pdfPage = 0;  // PDF の中でのページ番号(1から)。画像なら 0
    uint32_t pdfPages = 0; // その PDF のページ数。同じ PDF のページは、一覧で隣り合う
    LoadError error = LoadError::None; // 開けない PDF。1ページだけ並べる
    bool direct = false;
};

// 一覧の page 番目が PDF のとき、その PDF の最初のページの位置
inline size_t FirstOfFile(const PageInfo& info, size_t page) { return info.pdfPage ? page - (info.pdfPage - 1) : page; }

// 最後に見た位置として保存する文字列。画像は名前だけ、PDF は「scan.pdf|12」(| はファイル名に使えない)
std::string PagePosition(const PageInfo& page);

// 件数が多いので、作った後は変更せずに共有する。
using PageList = std::shared_ptr<const std::vector<PageInfo>>;

// 負: a が先、0: 同じ、正: b が先
using CompareNames = std::function<int(std::string_view a, std::string_view b)>;

// 対象の画像と PDF だけを残し、名前の昇順に並べる。PDF は、その位置に全ページを並べる。
std::vector<PageInfo> BuildPageList(std::vector<FileEntry> files, const CompareNames& compare);

// PagePosition の文字列が示すページ。なくなっていれば、順番がその次のページ。それもなければ最初
size_t FindPosition(const std::vector<PageInfo>& pages, std::string_view position, const CompareNames& compare);

} // namespace iv
