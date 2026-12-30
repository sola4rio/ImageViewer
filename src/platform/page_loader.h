#pragma once

#include "core/load_error.h"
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
};

struct LoadedPage {
    uint64_t id = 0;
    LoadError error = LoadError::None;
    Image image;
};

struct LoadedFolder {
    uint64_t id = 0;
    LoadError error = LoadError::None;
    std::vector<std::string> pages;
};

// フォルダーと画像を裏で読む。結果は溜めておき、UI スレッドが取り出す。
class PageLoader {
public:
    using LoadImageFunction = std::function<Image(const std::wstring&, Size, const std::stop_token&)>;

    // notify はワーカースレッドから呼ぶ。PageLoader の破棄後には呼ばない。
    explicit PageLoader(std::function<void()> notify, LoadImageFunction load = LoadImageFile);
    ~PageLoader();

    void OpenFolder(uint64_t id, std::wstring path);
    // 必要なページを優先順に渡す。前に渡した要求は取り消す。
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
