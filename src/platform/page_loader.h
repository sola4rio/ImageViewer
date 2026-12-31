#pragma once

#include "core/load_error.h"
#include "core/page_list.h"
#include "platform/folder_reader.h"
#include "platform/group_runner.h"
#include "platform/image_decoder.h"
#include "platform/latest_runner.h"
#include "platform/pdf_document.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace iv {

struct PageRequest {
    uint64_t id = 0;
    std::wstring path;
    Size area;
    std::shared_ptr<const FileBytes> file; // 読み込み済みなら、これを使う
    uint32_t pdfPage = 0; // PDF の中でのページ番号。画像なら 0
    bool direct = false;  // 直接開いてよい PDF
    std::shared_ptr<const PdfSource> pdf;
};

struct LoadedPage {
    uint64_t id = 0;
    LoadError error = LoadError::None;
    Image image;
};

struct FolderOptions {
    bool subfolders = false; // 画像がなければ、画像を含む直下のサブフォルダーを探す
    bool urgent = true;      // 待っているほかのフォルダーより先に読む
};

// subfolders を指定すると、見つけた順に1件ずつ届く。最後の1件は last が true で、pages がないこともある。
struct LoadedFolder {
    uint64_t id = 0;
    LoadError error = LoadError::None;
    std::wstring path; // サブフォルダーなら、そのパス
    bool last = true;
    PageList pages;
    int readConcurrency = 1; // この保存場所で同時に読む数
    bool external = false;   // 手元に複製する保存場所
    size_t remaining = 0;    // まだ調べていないサブフォルダーの数
    size_t unread = 0;       // これまでに調べて、読めなかったサブフォルダーの数
};

// フォルダーの一覧と、拡大用の画像を裏で読む。めくるための画像は Preloader が読む。
// 結果は溜めておき、UI スレッドが取り出す。
class PageLoader {
public:
    using ReadFolderFunction = std::function<std::vector<PageInfo>(const std::wstring&, const std::stop_token&)>;
    using LoadImageFunction = std::function<Image(const std::wstring&, Size, const std::stop_token&)>;
    using LoadPdfFunction = std::function<PdfSource(const std::wstring&, bool direct, const std::stop_token&)>;

    // notify はワーカースレッドから呼ぶ。PageLoader の破棄後には呼ばない。
    explicit PageLoader(std::function<void()> notify, LoadImageFunction load = LoadImageFile, ReadFolderFunction readFolder = ReadFolder,
                        LoadPdfFunction loadPdf = LoadPdf);
    ~PageLoader();

    // 接続先ごとに分けて読むので、応答しない場所がほかを止めない。
    void OpenFolder(uint64_t id, std::wstring path, FolderOptions options = {});
    void CancelFolder(uint64_t id) { folders_.Cancel(id); }
    void CancelFolders(std::span<const uint64_t> ids) { folders_.Cancel(ids); } // ids は昇順
    // 優先順に渡す。前に渡した要求は取り消す。
    void RequestPages(std::vector<PageRequest> pages);

    std::vector<LoadedFolder> TakeFolders();
    std::vector<LoadedPage> TakePages();

private:
    struct Mailbox;

    std::shared_ptr<Mailbox> mailbox_;
    LoadImageFunction load_;
    ReadFolderFunction readFolder_;
    LoadPdfFunction loadPdf_;
    GroupRunner folders_;
    LatestRunner pages_;
};

} // namespace iv
