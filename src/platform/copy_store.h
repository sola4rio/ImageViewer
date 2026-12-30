#pragma once

#include "core/page_list.h"
#include "platform/page_loader.h"
#include "platform/preloader.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace iv {

// 保存場所から読んだ画像を手元に複製し、切断中でも見られるようにする(docs/behavior.md 7章)。
// 書き込みと削除は、優先度を下げた1本のスレッドで行う。消すのは、記録にある複製だけ。
class CopyStore {
public:
    struct Options {
        std::wstring folder; // 複製先
        uint64_t capacity = 50ull << 30;
        std::chrono::seconds keep = std::chrono::hours(24 * 14);
        bool shrink = false; // フルHDに縮小する
        uint64_t lowSpace = 5ull << 30, enoughSpace = 6ull << 30;
        std::chrono::milliseconds retryInterval = std::chrono::seconds(60);  // 複製をやめた後、確かめ直すまで
        std::chrono::milliseconds roomTimeout{500}; // 書き込みを待つ分がいっぱいのとき、空くのを待つ時間
        std::chrono::milliseconds cleanupDelay = std::chrono::seconds(30);   // 起動してから、最初のクリーンアップまで
        std::chrono::milliseconds cleanupInterval = std::chrono::hours(24);
        // テストで差し替えられるようにする。空き容量を調べられなければ空
        std::function<std::optional<uint64_t>(const std::wstring&)> freeSpace;
        std::function<uint64_t()> now; // 1970年からの秒
    };
    enum class Status { Ok, LowSpace, Unavailable };

    // 前回の記録を裏で読む。notify は、記録を読んだときと状態が変わったときに、ワーカースレッドから呼ぶ。
    CopyStore(Options options, std::function<void()> notify);
    // 書いている途中の1件を待つ。最大 800ms で終わる。
    ~CopyStore();
    CopyStore(const CopyStore&) = delete;
    CopyStore& operator=(const CopyStore&) = delete;

    // 保存場所で確かめたファイルの一覧を伝える。複製の対象でないフォルダーなら、何もしない。
    void SetListing(const std::string& path, PageList pages, bool external);
    // 前回の一覧。なければ null
    PageList Listing(const std::string& path) const;
    // 新しく読んだ記録のフォルダー。PathKey の形で返す
    std::vector<std::string> TakeLoaded();
    // 利用者がフォルダーを見た。期限と、消す順番に使う
    void Touch(const std::string& path);

    Status State() const;
    uint64_t Bytes() const;
    size_t Count() const;
    // 記録を読み終え、待っている書き込みもない
    bool Idle() const;

    // 複製を先に使い、保存場所から読んだものを複製するようにする。返した関数は、CopyStore の破棄後も呼べる。
    Preloader::Functions Connect(Preloader::Functions functions) const;
    PageLoader::LoadImageFunction Connect(PageLoader::LoadImageFunction load) const;

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

} // namespace iv
