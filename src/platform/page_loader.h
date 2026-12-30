#pragma once

#include "core/load_error.h"
#include "core/page_list.h"
#include "platform/image_decoder.h"
#include "platform/latest_runner.h"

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
    std::shared_ptr<const std::vector<uint8_t>> file; // 読み込み済みなら、これを使う
};

struct LoadedPage {
    uint64_t id = 0;
    LoadError error = LoadError::None;
    Image image;
};

struct LoadedFolder {
    uint64_t id = 0;
    LoadError error = LoadError::None;
    PageList pages;
    int readConcurrency = 1; // この保存場所で同時に読む数
};

// フォルダーの一覧と、拡大用の画像を裏で読む。めくるための画像は Preloader が読む。
//結果は溜めておき、UI スレッドが取り出す。
class PageLoader {
public:
    using LoadImageFunction = std::function<Image(const std::wstring&, Size, const std::stop_token&)>;

    // notify はワーカースレッドから呼ぶ。PageLoader の破棄後には呼ばない。
    explicit PageLoader(std::function<void()> notify, LoadImageFunction load = LoadImageFile);
    ~PageLoader();

    void OpenFolder(uint64_t id, std::wstring path);
    // 優先順に渡す。前に渡した要求は取り消す。
    void RequestPages(std::vector<PageRequest> pages);

    std::vector<LoadedFolder> TakeFolders();
    std::vector<LoadedPage> TakePages();

private:
    struct Mailbox;

    std::shared_ptr<Mailbox> mailbox_;
    LoadImageFunction load_;
    LatestRunner folders_;
    LatestRunner pages_;
};

} // namespace iv
