#pragma once

#include "core/layout.h"
#include "platform/file_bytes.h"
#include "platform/handles.h"
#include "platform/image_decoder.h"

#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>

namespace iv {

// PDF の中身。メモリに読んだものか、開いたままのファイル。複数のスレッドから同時に読める。
struct PdfSource {
    FileBytes bytes;
    UniqueHandle file; // なければ bytes を使う
    uint64_t size = 0;
};

PdfSource PdfFromBytes(FileBytes bytes);
// 応答を待たずに読める場所のファイルだけに使う。描画の途中で応答がなくなると、ほかの PDF の描画も止まる。
// 開いている間も、ほかのアプリは削除と名前の変更ができる。
PdfSource OpenPdfFile(const std::wstring& path);
// direct なら直接開き、そうでなければ全体を読む
PdfSource LoadPdf(const std::wstring& path, bool direct, const std::stop_token& stop);

// Windows の部品(Windows.Data.Pdf)で開いた文書。UI スレッド(STA)では使わない。
// 失敗したら LoadFailure か std::bad_alloc を投げる。描画は OS の中で1つずつ行われ、並列にしても速くならない。
class PdfDocument {
public:
    explicit PdfDocument(std::shared_ptr<const PdfSource> source);
    ~PdfDocument();
    PdfDocument(const PdfDocument&) = delete;
    PdfDocument& operator=(const PdfDocument&) = delete;

    uint32_t PageCount() const;
    // page は 1 から。
    // どの大きさにも描けるので、縦横比を保ち、長い辺が 16384 の画像として扱う。画面に合わせる処理と拡大は、大きな画像と同じになる
    Size PageSize(uint32_t page) const;
    Image Render(uint32_t page, Size target) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ページ数を調べる。必要な部分だけを読む。応答しない場所でも使えて、途中で中止できる。
// 描画と違い、開く処理が止まっても、ほかの PDF の処理は止まらない(docs/perf/2026-12-31-pdf-check.md)。
uint32_t CountPdfPages(const std::wstring& path, const std::stop_token& stop);

// PDF を使っていたら、ここでプロセスを終える。使っていなければ何もしない。保存などの後始末を、すべて終えてから呼ぶ。
// 部品は、自分の描画装置をプロセスの終了処理の中で解放する。描画の部品のほうが先に読み込まれていると、そこで異常終了する(0xC000000D)。
void EndProcessAfterPdf(int code) noexcept;

} // namespace iv
