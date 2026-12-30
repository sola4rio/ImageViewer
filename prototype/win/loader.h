#pragma once
#include "decode.h"
#include "plan.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace proto {

struct PageSource {
    std::wstring path;
    uint64_t fileBytes = 0;
    int64_t pdfPage = -1; // 0 以上なら PDF のページ番号
};

struct Folder {
    std::wstring name;
    std::vector<PageSource> pages;
};

inline uint64_t MakeKey(uint32_t folder, uint32_t page) { return (uint64_t{folder} << 32) | page; }

struct LoaderStats {
    uint64_t decodedBytes = 0;
    uint64_t rawBytes = 0;
    uint64_t failures = 0;
    uint64_t outOfMemory = 0;
    uint64_t decodes = 0;   // 展開を終えた回数
    uint64_t discarded = 0; // 終えた時点で不要になっていて捨てた回数
};

// 先読み計画に従って読み込みと展開を行い、計画から外れたものを手放す。
class Loader {
public:
    // どちらのコールバックもワーカースレッドから呼ばれる。
    struct Callbacks {
        std::function<void(uint64_t key)> decoded;
        std::function<void()> measured; // TakeMeasured で受け取るまで、次は呼ばれない
        std::function<void(uint64_t planGeneration)> outOfMemory;
    };

    Loader(std::vector<Folder> folders, unsigned threads, Callbacks callbacks);
    ~Loader();
    Loader(const Loader&) = delete;
    Loader& operator=(const Loader&) = delete;

    const std::vector<Folder>& Folders() const { return folders_; }

    // 計画の世代番号を返す。outOfMemory の引数と比べ、古い計画の失敗を無視するために使う。
    uint64_t SetPlan(std::vector<PlanItem> plan, uint32_t maxWidth, uint32_t maxHeight);
    std::shared_ptr<const Image> Find(uint64_t key) const;
    bool Failed(uint64_t key) const;
    struct Measured { uint64_t key; Extent size; };
    // 前回の呼び出しの後に分かった、画像の縦横の画素数を受け取る。
    std::vector<Measured> TakeMeasured();
    // 計画のすべてを処理し、TakeMeasured も空になるまで待つ。時間切れなら false。
    bool WaitIdle(std::chrono::milliseconds timeout);
    LoaderStats Stats() const;
    // 待ちが終わらないときの調査用。未完了の項目を書き出す。
    void Dump() const;

private:
    struct Entry {
        std::shared_ptr<const Bytes> raw;
        std::shared_ptr<const Image> image;
        bool wantDecode = false;
        bool wantRaw = false;
        bool wantReduced = false;
        bool busy = false;
        bool failed = false;
        uint32_t imageGeneration = 0;
    };

    bool Satisfied(const Entry& e) const;
    void Work();
    void Reap();
    void Discard(std::shared_ptr<const void> p); // mutex_ を持って呼ぶ

    const std::vector<Folder> folders_;
    const Callbacks callbacks_;

    mutable std::mutex mutex_;
    std::condition_variable work_;
    std::condition_variable idle_;
    std::condition_variable reap_;
    std::unordered_map<uint64_t, Entry> entries_;
    std::vector<uint64_t> order_;
    size_t cursor_ = 0;
    size_t busy_ = 0;
    uint32_t maxWidth_ = 0;
    uint32_t maxHeight_ = 0;
    uint32_t sizeGeneration_ = 0;
    std::vector<std::shared_ptr<const void>> garbage_;
    std::vector<Measured> measured_;
    std::vector<bool> sizeKnown_; // フォルダーをまたいだ通し番号
    std::vector<size_t> firstIndex_;
    LoaderStats stats_;
    bool stop_ = false;
    bool stalled_ = false;     // 確保に失敗し、新しい計画を待っている
    bool recovering_ = false;  // 新しい計画で手放した分の解放を待っている
    bool reaping_ = false;
    uint64_t planGeneration_ = 0;

    std::vector<std::thread> threads_;
    std::thread reaper_;
};

// root の直下に画像があればそのフォルダー 1 件、なければ直下のサブフォルダーを返す。
std::vector<Folder> EnumerateFolders(const std::wstring& root);

} // namespace proto
