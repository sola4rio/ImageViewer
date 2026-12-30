#pragma once

#include "core/load_error.h"
#include "core/page_list.h"
#include "core/preload_plan.h"
#include "platform/image_decoder.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace iv {

// 計画に従って、裏で読み込みと展開を行い、計画から外れたものを手放す。
// メモリの使用量を集計し、上限を超える分は始めない。例外は、計画の先頭(表示中のページ)だけ。
class Preloader {
public:
    // テストで差し替えられるようにする。
    struct Functions {
        std::function<std::vector<uint8_t>(const std::wstring&, const std::stop_token&)> read = ReadImageFile;
        std::function<Size(std::span<const uint8_t>)> measure = MeasureImage;
        std::function<Image(std::span<const uint8_t>, Size)> decode = DecodeImageTo;
    };

    struct Event {
        enum class Kind { Measured, Decoded, Failed, OutOfMemory } kind;
        size_t page = 0;
        Size size; // Measured のとき、向きを反映した元の大きさ
    };

    // notify はワーカースレッドから呼ぶ。TakeEvents で受け取るまで、次は呼ばない。
    // decodeThreads が 0 なら、論理コア数から決める。
    explicit Preloader(std::function<void()> notify, Functions functions = {}, int decodeThreads = 0);
    // 応答しない読み込みがあっても、最大 800ms で終わる。
    ~Preloader();
    Preloader(const Preloader&) = delete;
    Preloader& operator=(const Preloader&) = delete;

    // フォルダーを切り替える。前のフォルダーの処理は中止し、待たずに切り離す。
    void SetFolder(std::wstring folder, PageList pages, int readThreads);
    void Clear();

    // 計画の1件目は、表示中のページにする。folder の番号は使わない。
    void SetPlan(const std::vector<PlanItem>& items, Size area, uint64_t limit);
    // 失敗したページを、もう一度読む対象に戻す。
    void Retry(size_t page);

    // なければ null。大きさや画質が計画と違っていても、差し替えるまでは今あるものを返す。
    std::shared_ptr<const Image> Find(size_t page) const;
    std::shared_ptr<const std::vector<uint8_t>> FindFile(size_t page) const;
    LoadError Error(size_t page) const;
    std::vector<Event> TakeEvents();

    // GPU へ転送した分など、ほかで使っている量を合計に含める。
    void SetExternalBytes(uint64_t bytes);
    uint64_t UsedBytes() const;
    uint64_t PeakBytes() const;
    // 計画をすべて終えたか
    bool Idle() const;

private:
    class Meter;
    struct Session;

    std::function<void()> notify_;
    Functions functions_;
    int decodeThreads_;
    std::shared_ptr<Meter> meter_;
    std::shared_ptr<Session> session_; // なければ null
};

} // namespace iv
