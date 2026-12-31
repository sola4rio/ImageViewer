#pragma once

#include "core/load_error.h"
#include "core/page_list.h"
#include "core/preload_plan.h"
#include "platform/image_decoder.h"
#include "platform/pdf_document.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace iv {

// フォルダーの番号と、その中のページ
struct PageKey {
    uint64_t folder = 0;
    size_t page = 0;
    bool operator==(const PageKey&) const = default;
};

// 計画に従って、裏で読み込みと展開を行い、計画から外れたものを手放す。
// メモリの使用量を集計し、上限を超える分は始めない。例外は、表示中のページだけ。
// 読み込むスレッドは接続先(サーバーかドライブ)ごとに持ち、応答しない場所がほかを止めないようにする。
class Preloader {
public:
    // テストで差し替えられるようにする。
    struct Copy {
        FileBytes bytes;
        Size original; // 縮小版なら、元の大きさ。そのままの複製なら 0
    };
    using FindCopyFunction = std::function<bool(const PageInfo&)>;
    struct Functions {
        std::function<FileBytes(const std::wstring&, const std::stop_token&)> read = ReadImageFile;
        std::function<Size(std::span<const uint8_t>)> measure = MeasureImage;
        std::function<Image(std::span<const uint8_t>, Size)> decode = DecodeImageTo;

        // PDF の中身。読めた量を done に書く。直接開く PDF には使わない
        std::function<FileBytes(const std::wstring&, const std::stop_token&, std::atomic<uint64_t>& done)> readPdf = ReadFileBytes;

        // 手元の複製。CopyStore がつなぐ。使わないときは空
        std::function<FindCopyFunction(const std::wstring& folder)> copies; // 複製しないフォルダーなら空を返す
        std::function<Copy(const std::wstring& folder, const PageInfo&, const std::stop_token&)> readCopy;
        std::function<PdfSource(const std::wstring& folder, const PageInfo&)> openCopy; // PDF の複製を、直接開く
        // PDF を保存場所から少しずつ読み、複製に書いてから開く。複製できなければ空を返し、readPdf で読む。保存場所から読めなければ例外を投げる
        std::function<std::optional<PdfSource>(const std::wstring& folder, const PageInfo&, const std::stop_token&, std::atomic<uint64_t>& done)> copyPdf;
        std::function<void(const std::wstring& folder, const PageInfo&)> badCopy; // 読めないか、開けない
        std::function<void(const std::wstring& folder, const PageInfo&, std::shared_ptr<const FileBytes>)> loaded; // 保存場所から読んだ
    };

    struct Event {
        enum class Kind { Measured, Decoded, Failed, OutOfMemory } kind;
        PageKey key;
        Size size; // Measured のとき、向きを反映した元の大きさ
    };

    struct Progress {
        uint64_t done = 0, total = 0;
    };

    // notify はワーカースレッドから呼ぶ。TakeEvents で受け取るまで、次は呼ばない。
    // decodeThreads が 0 なら、論理コア数から決める。
    explicit Preloader(std::function<void()> notify, Functions functions = {}, int decodeThreads = 0);
    // 応答しない読み込みがあっても、最大 800ms で終わる。
    ~Preloader();
    Preloader(const Preloader&) = delete;
    Preloader& operator=(const Preloader&) = delete;

    // フォルダーを加える。同じ番号があれば、中身を捨てて置き換える。readThreads は、接続先ごとに一番大きい値を使う。
    // previous を渡すと、ページごとに前の番号の中身を引き継ぐ。範囲外の番号なら引き継がない。その後、計画を渡し直す。
    void SetFolder(uint64_t id, std::wstring path, PageList pages, int readThreads, const std::vector<size_t>& previous = {});
    // 処理を中止し、待たずに切り離す。
    void RemoveFolder(uint64_t id) { RemoveFolders(std::span(&id, 1)); }
    // ids は昇順。1件ずつ外すと、そのたびに全部のスレッドを起こし、ロックを奪い合う
    void RemoveFolders(std::span<const uint64_t> ids);
    void Clear();

    // ids は、計画の中のフォルダーの位置に対応する番号。加えていないフォルダーのページは無視する。
    void SetPlan(const Plan& plan, const std::vector<uint64_t>& ids, Size area, uint64_t limit);
    // 失敗したページを、もう一度読む対象に戻す。
    // 認証エラーの後は、RetryFolder を呼ぶまで、読まずに失敗させる(アカウントのロックを防ぐため)。
    void Retry(PageKey key);
    // フォルダーのすべての失敗を取り消す。接続先も、もう一度試す。
    void RetryFolder(uint64_t id);
    // フォルダーの読み込みをいったん打ち切り、key のページを「中止」にする。PDF なら全ページ。その後、計画を渡し直す。
    void Interrupt(PageKey key);

    // なければ null。大きさや画質が計画と違っていても、差し替えるまでは今あるものを返す。
    std::shared_ptr<const Image> Find(PageKey key) const;
    std::shared_ptr<const FileBytes> FindFile(PageKey key) const;
    // 読み込み済みの PDF。なければ null
    std::shared_ptr<const PdfSource> FindPdf(PageKey key) const;
    // PDF を読んでいる途中なら、その進み具合
    std::optional<Progress> ReadProgress(PageKey key) const;
    LoadError Error(PageKey key) const;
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
