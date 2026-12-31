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
#include <utility>
#include <vector>

namespace iv {

// 保存場所から読んだ画像を手元に複製し、切断中でも見られるようにする(docs/behavior.md 7章)。
// 書き込みと削除は、優先度を下げた1本のスレッドで行う。消すのは、記録にある複製だけ。
class CopyStore {
public:
    struct Options {
        std::wstring folder; // 複製先
        bool enabled = true; // false なら新しい複製を作らない。既にある分は使い、期限が来たら消す
        std::vector<std::wstring> oldFolders; // 前の複製先。記録にある複製を、裏で消す
        bool waitForSettings = false; // 最初の Configure まで、何も読み書きしない
        uint64_t capacity = 50ull << 30;
        std::chrono::seconds keep = std::chrono::hours(24 * 14);
        int keepRating = 0; // 評価がこれ以上なら、keep を過ぎても残す。0 なら残さない
        bool shrink = false; // shrinkSize に収まる大きさへ縮小する
        Size shrinkSize{1920, 1080};
        uint64_t lowSpace = 5ull << 30, enoughSpace = 6ull << 30;
        std::chrono::milliseconds retryInterval = std::chrono::seconds(60);  // 複製をやめた後、確かめ直すまで
        std::chrono::milliseconds roomTimeout{500}; // 書き込みを待つ分がいっぱいのとき、空くのを待つ時間
        std::chrono::milliseconds cleanupDelay = std::chrono::seconds(30);   // 起動してから、最初のクリーンアップまで
        std::chrono::milliseconds cleanupInterval = std::chrono::hours(24);
        // テストで差し替えられるようにする。空き容量を調べられなければ空
        std::function<std::optional<uint64_t>(const std::wstring&)> freeSpace;
        std::function<uint64_t()> now; // 1970年からの秒
        std::function<void(uint64_t done)> copying; // PDF を少し書くたびに、読み込みのスレッドから呼ぶ。テスト用で、普段は空
    };
    enum class Status { Ok, LowSpace, Unavailable };
    // 動かしたまま変えられるもの。意味は Options と同じ
    struct Settings {
        std::wstring folder;
        bool enabled = true;
        uint64_t capacity = 0;
        std::chrono::seconds keep{};
        bool shrink = false;
        std::vector<std::wstring> oldFolders;
        Size shrinkSize{1920, 1080};
        int keepRating = 0;
    };
    // 複製の使用量と、全削除の様子
    struct Storage {
        uint64_t bytes = 0;
        size_t count = 0;
        bool counted = false;  // 記録を読み終え、数が確かになった
        bool clearing = false; // 削除の途中
        size_t left = 0;       // 前の削除で、使用中などで消せなかった数
        bool failed = false;   // 前の削除を、メモリの不足などで続けられなかった
    };

    // 前回の記録を裏で読む。notify は、記録を読んだとき、状態が変わったとき、前の複製先を消し終えたときに、ワーカースレッドから呼ぶ。
    CopyStore(Options options, std::function<void()> notify);
    // 書いている途中の1件を待つ。最大 800ms で終わる。
    ~CopyStore();
    CopyStore(const CopyStore&) = delete;
    CopyStore& operator=(const CopyStore&) = delete;

    // 待たずに戻り、裏で切り替える。folder を変えたら、前の場所の複製は使わない。
    void Configure(Settings settings);
    // 記録にある複製を、裏ですべて消す。待っている書き込みは捨てる。
    // 今あるフォルダーは、次の Touch か次の起動まで、複製し直さない。
    void Clear();
    // 消した分は戻らない。残りは使い続ける
    void CancelClear();
    // 複製を消し終えた、前の複製先
    std::vector<std::wstring> TakeCleared();

    // 保存場所で確かめたファイルの一覧を伝える。複製の対象でないフォルダーなら、何もしない。
    void SetListing(const std::string& path, PageList pages, bool external);
    // 複製の記録があるフォルダーの一覧を、画像を消した後のものに替える。除いた画像の複製も消す
    void ReplaceListing(const std::string& path, PageList pages);
    // 前回の一覧。なければ null
    PageList Listing(const std::string& path) const;
    // 新しく読んだ記録のフォルダー。PathKey の形で返す
    std::vector<std::string> TakeLoaded();
    // 利用者がフォルダーを開いた。最後に見た日時を、期限と、消す順番に使う
    void Touch(const std::string& path);
    // 開いたまま見続けている。日時だけを新しくし、全削除の後の複製は再開しない
    void KeepViewing(const std::string& path);

    // 変わった評価を伝える。フォルダーは PathKey の形。次に消すときから、順番に使う。
    // waitForSettings なら、最初の Configure より前に、保存していた評価を渡す
    void SetRatings(const std::vector<std::pair<std::string, int>>& ratings);

    Status State() const; // 新しい複製を作らない設定なら Ok
    uint64_t Bytes() const;
    size_t Count() const;
    Storage Used() const;
    bool HasCopies(const std::string& path) const;
    // 記録を読み終え、待っている書き込みもない
    bool Idle() const;

    // 複製を先に使い、保存場所から読んだものを複製するようにする。返した関数は、CopyStore の破棄後も呼べる。
    Preloader::Functions Connect(Preloader::Functions functions) const;
    PageLoader::LoadImageFunction Connect(PageLoader::LoadImageFunction load) const;
    PageLoader::LoadPdfFunction Connect(PageLoader::LoadPdfFunction load) const;
    // フォルダーを読む関数。前回から変わっていない PDF は、開かずに、記録のページ数を使う
    PageLoader::ReadFolderFunction FolderReader() const;
private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

} // namespace iv
