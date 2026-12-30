#pragma once

#include "platform/group_runner.h"
#include "platform/image_decoder.h"
#include "platform/preloader.h"

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace iv {

// 展開済みの画像を area に収まる大きさへ縮める。透明な部分は background(0xRRGGBB)で塗る。COM の初期化が必要。
Image MakeThumbnail(const Image& image, Size area, uint32_t background);

// タイルに使う小さな画像を裏で作り、必要な分だけ持つ。フォルダーごとに1枚。
class ThumbnailCache {
public:
    using ImagePtr = std::shared_ptr<const Image>;

    // notify はワーカースレッドから呼ぶ。
    ThumbnailCache(std::function<void()> notify, uint32_t background);
    ~ThumbnailCache();

    // wanted にないものは手放し、まだないものを作り始める。source は、展開済みの画像がなければ null を返す。
    void Update(const std::vector<PageKey>& wanted, Size area, const std::function<ImagePtr(PageKey)>& source);
    // 元の画像が変わった。次の Update で作り直す
    void Invalidate(uint64_t folder);
    // できあがったものを受け取り、そのフォルダーの番号を返す。
    std::vector<uint64_t> TakeFinished();
    // なければ null。作り直している間は、前のものを返す。
    ImagePtr Find(uint64_t folder) const;
    uint64_t Bytes() const;

private:
    struct Mailbox;
    struct Entry {
        PageKey page; // 作り始めたページと大きさ
        Size area;
        uint64_t request = 0;
        ImagePtr image;
    };

    std::shared_ptr<Mailbox> mailbox_;
    uint32_t background_;
    uint64_t lastRequest_ = 0;
    std::unordered_map<uint64_t, Entry> entries_;
    GroupRunner runner_;
};

} // namespace iv
