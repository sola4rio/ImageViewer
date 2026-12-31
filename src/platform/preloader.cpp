#include "platform/preloader.h"

#include "core/reload_queue.h"
#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/location.h"
#include "platform/win_error.h"

#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <new>
#include <optional>
#include <system_error>
#include <thread>
#include <unordered_map>

namespace iv {

namespace {

// 展開中の一時的なメモリが増えすぎないよう、スレッド数を抑える。
constexpr int kMaxDecodeThreads = 8;
// ワーカーが、確保の失敗を気にせずに追加できる件数。計画の件数より十分に大きい。
constexpr size_t kReserved = kMaxPlanItems * 4;
constexpr int kCopyReads = 4; // 複製を同時に読む数
constexpr int kMaxMemoryFailures = 4; // 同じページで続けて失敗したら、あきらめる

int DefaultDecodeThreads()
{
    return std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, kMaxDecodeThreads);
}

} // namespace

class Preloader::Meter {
public:
    void Add(uint64_t bytes)
    {
        const uint64_t now = used_ += bytes;
        uint64_t peak = peak_;
        while (now > peak && !peak_.compare_exchange_weak(peak, now)) {}
    }
    void Remove(uint64_t bytes) { used_ -= bytes; }
    uint64_t Used() const { return used_; }
    uint64_t Peak() const { return peak_; }

    uint64_t external = 0; // UI スレッドだけが使う

private:
    std::atomic<uint64_t> used_ = 0, peak_ = 0;
};

struct Preloader::Session {
    // 使用量に数えた分。破棄すると戻る。
    class Charge {
    public:
        Charge() = default;
        Charge(std::shared_ptr<Meter> meter, uint64_t bytes) : meter_(std::move(meter)), bytes_(bytes) { meter_->Add(bytes_); }
        Charge(Charge&& other) noexcept : meter_(std::move(other.meter_)), bytes_(std::exchange(other.bytes_, 0)) {}
        Charge& operator=(Charge&&) = delete;
        ~Charge() { if (meter_) meter_->Remove(bytes_); }

    private:
        std::shared_ptr<Meter> meter_;
        uint64_t bytes_ = 0;
    };
    struct Pdf {
        PdfSource source;
        Charge charge;
    };
    struct File {
        FileBytes bytes;
        Charge charge;
        bool copy = false; // 手元の複製から読んだ
        Size original;     // 縮小版なら、元の大きさ
        Size pixels;       // 縮小版なら、その大きさ
        std::shared_ptr<const Pdf> pdf; // PDF なら、同じファイルのページで共有する。bytes は使わない
    };
    struct Picture {
        Image image;
        Charge charge;
    };
    struct Entry {
        std::shared_ptr<const File> file;
        std::shared_ptr<const Picture> picture;
        Size source; // 0 なら未確認
        bool wantFile = false, wantDecode = false, wantReduced = false;
        bool reading = false, decoding = false;
        int memoryFailures = 0;
        LoadError error = LoadError::None;
        bool hasCopy = false, needOriginal = false; // 複製がある。縮小版では足りないので、保存場所から読む

        // PDF の最初のページだけが使う。同じ PDF のページは、中身を1回だけ読んで共有する
        std::weak_ptr<const File> shared;
        std::shared_ptr<std::atomic<uint64_t>> progress; // 読んでいる途中でなければ null
        uint64_t counted = 0; // 最後に大きさを数えた Pick の番号
        bool inMemory = false; // 複製できなかった。全体をメモリに読む

        bool UseCopy() const { return hasCopy && !needOriginal; }
    };
    enum class Work { Read, Decode, Pdf }; // PDF の描画は並列にできないので、専用のスレッド1つで行う

    // 読み込むスレッドの組。使うフォルダーがなくなったら、スレッドを終える。
    struct Connection {
        std::wstring name;
        size_t folders = 0;
        bool closed = false;
        int threads = 1;
        LoadError error = LoadError::None; // 接続先が使えない。読めるまで、表示中のページだけを試す
    };
    struct Folder {
        uint64_t id = 0;
        std::wstring path;
        PageList pages;
        std::shared_ptr<Connection> connection;
        std::shared_ptr<std::vector<Entry>> entries; // 外したら null
        FindCopyFunction findCopy; // 複製しないなら空
        std::stop_source stop;
        size_t reading = 0, copying = 0, decoding = 0; // 処理中の件数。reading は保存場所から、copying は複製から読む分
        bool removed = false; // Remove の途中
        size_t replaced = 0; // 外したときに、代わりを用意した読み込みスレッドの数
    };
    struct Ref {
        Folder* folder = nullptr; // folders が持つ
        size_t page = 0;
        bool operator==(const Ref&) const = default;
        Entry& Get() const { return (*folder->entries)[page]; }
        const PageInfo& Info() const { return (*folder->pages)[page]; }
        // PDF なら、その最初のページ。画像なら自分
        Entry& Lead() const { return (*folder->entries)[FirstOfFile(Info(), page)]; }
        PageKey Key() const { return {folder->id, page}; }
    };

    std::shared_ptr<Meter> meter;
    Functions functions;
    std::function<void()> notify;

    mutable std::mutex mutex;
    std::condition_variable wake, reap, finished;
    std::vector<std::shared_ptr<Folder>> folders;
    std::vector<std::shared_ptr<Connection>> connections;
    std::shared_ptr<Connection> copies; // 複製を読むスレッドの組。保存場所の応答を待たない
    std::vector<Ref> order;  // 計画の優先順
    bool hasCurrent = false; // 計画の先頭が、表示中のページ
    size_t firstPending = 0; // これより前は完了している
    Size area;
    uint64_t limit = 0;
    std::vector<Event> events;
    std::vector<std::shared_ptr<const void>> garbage;
    size_t reading = 0, decoding = 0, threads = 0;
    bool closed = false;
    bool stalled = false;    // 確保に失敗し、新しい計画を待っている
    bool recovering = false; // 新しい計画で手放した分の解放を待っている
    bool reaping = false;
    bool pdfThread = false;  // PDF を描くスレッドがある
    uint64_t picks = 0;

    // ---- ここから下は mutex を持って呼ぶ

    std::shared_ptr<Folder> FindFolder(uint64_t id) const
    {
        const auto it = std::ranges::find(folders, id, &Folder::id);
        return it == folders.end() ? nullptr : *it;
    }
    // なければ null
    Entry* FindEntry(PageKey key) const
    {
        const auto it = std::ranges::find(folders, key.folder, &Folder::id);
        if (it == folders.end() || key.page >= (*it)->entries->size()) return nullptr;
        return &(*(*it)->entries)[key.page];
    }
    bool IsCurrent(size_t index) const { return hasCurrent && index == 0; }
    bool IsCurrent(const Ref& ref) const { return hasCurrent && ref == order.front(); }

    // 接続先が使えないので、読むのを見合わせている
    bool Blocked(const Ref& ref, bool current) const
    {
        return !current && ref.folder->connection->error != LoadError::None && !ref.Get().file && !ref.Get().UseCopy();
    }

    bool PictureReady(const Entry& e, bool current) const
    {
        if (!e.picture) return false;
        const Image& image = e.picture->image;
        if (image.size == DecodeTarget(image.sourceSize, area, e.wantReduced)) return true;
        return current && image.size == DecodeTarget(image.sourceSize, area, false); // 表示中の画質は下げない
    }
    bool Complete(const Entry& e, bool current) const
    {
        return e.error != LoadError::None || ((!e.wantDecode || PictureReady(e, current)) && (!e.wantFile || e.file));
    }

    // PDF を、メモリに載せずに、複製へ書きながら読む
    bool Streams(const Ref& ref) const
    {
        return ref.Info().pdfPage && !ref.Info().direct && !ref.Get().UseCopy() && ref.folder->findCopy && functions.copyPdf && !ref.Lead().inMemory;
    }
    // 読むと増えるメモリの量。PDF は、読むまでの間に1回だけ数える
    uint64_t ReadBytes(const Ref& ref) const
    {
        const PageInfo& info = ref.Info();
        if (info.direct || info.error != LoadError::None || (info.pdfPage && (ref.Get().UseCopy() || Streams(ref)))) return 0;
        if (info.pdfPage && std::exchange(ref.Lead().counted, picks) == picks) return 0;
        return info.bytes;
    }
    // 同じ PDF のページが読み終えていれば、それを使う
    static void ShareFile(const Ref& ref)
    {
        Entry& e = ref.Get();
        if (ref.Info().pdfPage && !e.file) e.file = ref.Lead().shared.lock();
    }

    // connection は、読み込みのときだけ使う
    std::optional<Ref> Pick(Work work, const Connection* connection, bool& waitingForRoom)
    {
        waitingForRoom = false;
        if (stalled || (recovering && (reaping || !garbage.empty()))) return std::nullopt;
        recovering = false;
        while (firstPending < order.size() && Complete(order[firstPending].Get(), IsCurrent(firstPending))) ++firstPending;
        ++picks;
        uint64_t promised = 0; // 優先順が前の、これから読んで展開する分
        for (size_t i = firstPending; i < order.size(); ++i) {
            const Ref& ref = order[i];
            const Entry& e = ref.Get();
            const bool current = IsCurrent(i);
            if (Complete(e, current) || Blocked(ref, current)) continue;
            // 展開は、保存場所の応答を待っているだけなら、複製から読んだほかのページを先に進める
            const bool mine = work != Work::Read ? e.file || e.UseCopy() || !ref.folder->findCopy : (e.UseCopy() ? copies : ref.folder->connection).get() == connection;
            const bool unread = !e.file && !e.reading && !e.decoding && !ref.Lead().progress;
            const bool eligible = work == Work::Read ? mine && unread
                                                     : (work == Work::Pdf) == (ref.Info().pdfPage != 0) && e.file && !e.decoding && e.wantDecode && !PictureReady(e, current);
            const uint64_t readBytes = unread ? ReadBytes(ref) : 0;
            if (eligible) {
                // 元ファイルだけで枠が埋まって展開できなくならないよう、展開の分も空いてから読む。
                const uint64_t need = work != Work::Read ? DecodeBytes(e) : promised + readBytes + (e.wantDecode ? DecodeBytes(e) : 0);
                // 表示中のページは上限の例外。ただし、手放した分の解放が済むまで待ち、超過が何枚も重ならないようにする。
                if (meter->Used() + need <= limit || (current && garbage.empty() && !reaping)) return ref;
                waitingForRoom = true; // 解放が進めば始められる。後ろの小さいものに先を越させない
                if (work != Work::Read && decoding == 0 && garbage.empty() && !reaping) MakeRoom(i);
                return std::nullopt;
            }
            promised += readBytes; // ほかの接続先が読む分
            if (!e.decoding && e.wantDecode && !PictureReady(e, current)) promised += DecodeBytes(e);
            // 表示中のページができるまで、ほかを始めない。別の接続先から読むのは、邪魔にならないので始める
            if (current && mine) return std::nullopt;
        }
        return std::nullopt;
    }
    // 大きさが分かるまでは、表示領域いっぱいと見なす。
    uint64_t DecodeBytes(const Entry& e) const { return DecodedBytes(DecodeTarget(e.source.width ? e.source : area, area, e.wantReduced)); }
    // 計画が変わって枠が足りなくなったとき、後ろの、作り直せるものから手放す。
    void MakeRoom(size_t index)
    {
        for (size_t i = order.size(); i-- > index + 1;) {
            Entry& e = order[i].Get();
            if (e.picture && !PictureReady(e, false)) return Discard(e.picture);
            if (e.file && !e.wantFile && !e.decoding) return Discard(e.file);
        }
    }

    // 解放を専用のスレッドに任せる。
    template <class T>
    void Discard(std::shared_ptr<T>& item)
    {
        if (!item) return;
        if (garbage.size() < garbage.capacity()) {
            garbage.push_back(std::move(item));
            reap.notify_one();
        }
        item.reset();
    }
    void Post(Event event)
    {
        if (closed || events.size() == events.capacity()) return;
        events.push_back(event);
        if (events.size() == 1) notify();
    }
    void DropUnwanted(Entry& e)
    {
        if (!e.wantDecode) Discard(e.picture);
        if (!e.wantFile && !e.wantDecode) Discard(e.file);
        if (!e.file && !e.picture) e.needOriginal = false;
    }
    void OnFailure(const Ref& ref, LoadError error)
    {
        Entry& e = ref.Get();
        if (IsConnectionError(error)) ref.folder->connection->error = error;
        if (error == LoadError::OutOfMemory && ++e.memoryFailures < kMaxMemoryFailures) {
            stalled = true;
            Post({Event::Kind::OutOfMemory, ref.Key()});
            return;
        }
        e.error = error;
        if (error == LoadError::OutOfMemory) Post({Event::Kind::OutOfMemory, ref.Key()});
        Post({Event::Kind::Failed, ref.Key()});
    }
    // 複製が壊れていた。同じ PDF のほかのページも、使うのをやめる
    void DropPdfCopy(const Ref& ref)
    {
        const std::shared_ptr<const File> bad = ref.Get().file;
        ref.Lead().shared.reset();
        const size_t first = FirstOfFile(ref.Info(), ref.page);
        for (size_t page = first; page < first + ref.Info().pdfPages; ++page) {
            Entry& e = (*ref.folder->entries)[page];
            e.hasCopy = false;
            if (bad && e.file == bad) Discard(e.file);
        }
    }
    // PDF を読めなかった。同じ PDF を、ページの数だけ読み直さない
    void OnPdfFailure(const Ref& ref, LoadError error)
    {
        OnFailure(ref, error);
        if (ref.Get().error == LoadError::None) return; // もう一度試す
        const size_t first = FirstOfFile(ref.Info(), ref.page);
        for (size_t page = first; page < first + ref.Info().pdfPages; ++page) {
            const Ref other{ref.folder, page};
            if (page == ref.page || other.Get().error != LoadError::None) continue;
            other.Get().error = error;
            if (other.Get().wantDecode) Post({Event::Kind::Failed, other.Key()});
        }
    }

    // 処理中のものは、終わったときに結果を捨てる。
    template <class Match>
    void Remove(const std::shared_ptr<Session>& self, Match&& match)
    {
        bool any = false;
        for (const auto& folder : folders) any |= folder->removed = match(folder->id);
        if (!any) return;
        if (hasCurrent && !order.empty() && order.front().folder->removed) hasCurrent = false;
        std::erase_if(order, [](const Ref& ref) { return ref.folder->removed; });
        firstPending = 0;
        for (const auto& folder : folders) {
            if (!folder->removed) continue;
            folder->stop.request_stop();
            reading -= folder->reading + folder->copying;
            decoding -= folder->decoding;
            Discard(folder->entries);
            if (--folder->connection->folders == 0) folder->connection->closed = true;
        }
        std::erase_if(connections, [](const auto& connection) { return connection->closed; });
        // 応答を待っているスレッドの代わりを用意する。用意できなければ、戻るのを待って使う
        try {
            for (const auto& folder : folders) {
                if (!folder->removed || folder->connection->closed) continue;
                for (; folder->replaced < folder->reading; ++folder->replaced) Start(self, Work::Read, folder->connection);
            }
        } catch (const std::system_error& e) {
            LogFailure(e.what(), 0);
        }
        std::erase_if(folders, [](const auto& folder) { return folder->removed; });
        wake.notify_all();
    }

    static void Start(const std::shared_ptr<Session>& self, Work work, std::shared_ptr<Connection> connection)
    {
        std::thread(Run, self, work, std::move(connection)).detach();
        ++self->threads;
    }

    // ---- ワーカー

    template <class Function>
    static LoadError Guard(Function&& function) noexcept
    {
        try {
            function();
            return LoadError::None;
        } catch (const LoadFailure& e) {
            return e.Reason();
        } catch (const std::bad_alloc&) {
            return LoadError::OutOfMemory;
        } catch (const std::exception& e) {
            LogFailure(e.what(), 0);
        } catch (...) {
            LogFailure("Preloader: unknown exception", 0);
        }
        return LoadError::ReadFailed;
    }

    // PDF を読むか開き、同じ PDF のページに渡す。続けてよければ true
    bool ReadPdf(const Ref& ref, std::unique_lock<std::mutex>& lock)
    {
        const std::shared_ptr<Folder> folder = FindFolder(ref.folder->id);
        const bool copy = ref.Get().UseCopy(), streams = Streams(ref);
        if (!copy && ref.Info().error == LoadError::None && !ref.Info().direct && folder->connection->error == LoadError::Authentication)
            return OnPdfFailure(ref, LoadError::Authentication), true;
        std::shared_ptr<std::atomic<uint64_t>> progress;
        if (const LoadError failed = Guard([&] { progress = std::make_shared<std::atomic<uint64_t>>(0); }); failed != LoadError::None) return OnPdfFailure(ref, failed), true;
        ref.Lead().progress = progress;
        ref.Get().reading = true;
        ++reading;
        ++(copy ? folder->copying : folder->reading);
        const PageList pages = folder->pages;
        const PageInfo& info = (*pages)[ref.page];
        std::shared_ptr<const File> file;
        LoadError error = info.error; // 一覧を作るときに、開けないと分かっている
        if (error == LoadError::None) {
            Charge charge(meter, info.direct || copy || streams ? 0 : info.bytes);
            lock.unlock();
            error = Guard([&] {
                const std::wstring path = JoinPath(folder->path, ToWide(info.name));
                std::optional<PdfSource> source;
                if (copy) source = functions.openCopy(folder->path, info);
                else if (streams) source = functions.copyPdf(folder->path, info, folder->stop.get_token(), *progress);
                else source = info.direct ? OpenPdfFile(path) : PdfFromBytes(functions.readPdf(path, folder->stop.get_token(), *progress));
                if (!source) return; // 複製できない
                auto pdf = std::make_shared<const Pdf>(std::move(*source), std::move(charge));
                file = std::make_shared<const File>(FileBytes(), Charge(), copy, Size{}, Size{}, std::move(pdf));
            });
            if (copy && error != LoadError::None && error != LoadError::OutOfMemory && !folder->stop.stop_requested()) functions.badCopy(folder->path, info);
            lock.lock();
        }
        if (!folder->entries) {
            Discard(file);
            if (copy || folder->replaced == 0) return true;
            --folder->replaced;
            return false;
        }
        --reading;
        --(copy ? folder->copying : folder->reading);
        ref.Get().reading = false;
        ref.Lead().progress.reset();
        if (closed) return true;
        if (copy && error != LoadError::None && error != LoadError::OutOfMemory) { // 保存場所から読み直す
            DropPdfCopy(ref);
            return true;
        }
        if (error != LoadError::None) return OnPdfFailure(ref, error), true;
        ref.Lead().inMemory = !file; // 次に読むときは、また複製を試す
        if (!file) return true;
        if (!copy) folder->connection->error = LoadError::None;
        ref.Lead().shared = file;
        const size_t first = FirstOfFile(info, ref.page);
        for (size_t page = first; page < first + info.pdfPages; ++page) {
            Entry& e = (*folder->entries)[page];
            e.error = LoadError::None;
            if (e.wantDecode || e.wantFile) e.file = file;
        }
        firstPending = 0; // 失敗を取り消したページ
        Discard(file);
        return true;
    }

    // このスレッドを続けてよければ true
    bool Read(const Ref& ref, std::unique_lock<std::mutex>& lock)
    {
        if (ref.Info().pdfPage) return ReadPdf(ref, lock);
        const std::shared_ptr<Folder> folder = FindFolder(ref.folder->id); // 途中で外されても残す
        const bool copy = ref.Get().UseCopy();
        if (!copy && folder->connection->error == LoadError::Authentication) return OnFailure(ref, LoadError::Authentication), true;
        ref.Get().reading = true;
        ++reading;
        ++(copy ? folder->copying : folder->reading);
        const std::shared_ptr<const std::vector<PageInfo>> pages = folder->pages;
        const PageInfo& info = (*pages)[ref.page];
        std::shared_ptr<const File> file;
        Size source;
        LoadError error = LoadError::None;
        {
            Charge charge(meter, info.bytes); // 確保する前に数える
            lock.unlock();
            error = Guard([&] {
                Copy data;
                if (copy) data = functions.readCopy(folder->path, info, folder->stop.get_token());
                else data.bytes = functions.read(JoinPath(folder->path, ToWide(info.name)), folder->stop.get_token());
                const Size pixels = functions.measure(data.bytes);
                const bool shrunk = data.original.width != 0;
                source = shrunk ? data.original : pixels;
                file = std::make_shared<const File>(std::move(data.bytes), std::move(charge), copy, data.original, shrunk ? pixels : Size{});
            });
            if (copy && error != LoadError::None && error != LoadError::OutOfMemory && !folder->stop.stop_requested()) functions.badCopy(folder->path, info);
        }
        lock.lock();
        if (!folder->entries) {
            Discard(file);
            if (copy || folder->replaced == 0) return true;
            --folder->replaced;
            return false;
        }
        --reading;
        --(copy ? folder->copying : folder->reading);
        Entry& e = ref.Get();
        e.reading = false;
        if (closed) return true;
        if (copy && error != LoadError::None && error != LoadError::OutOfMemory) {
            e.hasCopy = false; // 保存場所から読み直す
            return true;
        }
        if (error != LoadError::None) return OnFailure(ref, error), true;
        if (!copy) folder->connection->error = LoadError::None;
        if (e.source != source) {
            e.source = source;
            Post({Event::Kind::Measured, ref.Key(), source});
        }
        const std::shared_ptr<const FileBytes> bytes(file, &file->bytes);
        e.file = std::move(file);
        DropUnwanted(e);
        if (!copy && folder->findCopy && functions.loaded) {
            lock.unlock();
            wake.notify_all();
            Guard([&] { functions.loaded(folder->path, info, bytes); }); // 複製できなくても、表示には影響しない
            lock.lock();
        }
        return true;
    }

    // PDF を描くスレッドが開いている文書。続けて同じ PDF を描くので、しばらく開いておく
    class PdfCache {
    public:
        const PdfDocument& Get(const std::shared_ptr<const Pdf>& pdf)
        {
            const auto it = std::ranges::find_if(open_, [&](const Item& item) { return item.key.lock() == pdf; });
            if (it != open_.end() && it->drawn < kMaxDrawn) {
                std::rotate(open_.begin(), it, it + 1);
                ++open_.front().drawn;
                return *open_.front().document;
            }
            if (it != open_.end()) open_.erase(it);
            if (open_.size() >= kMaxOpen) open_.pop_back();
            auto document = std::make_unique<PdfDocument>(std::shared_ptr<const PdfSource>(pdf, &pdf->source));
            open_.insert(open_.begin(), Item{pdf, std::move(document), 1});
            return *open_.front().document;
        }
        // 開いている文書のほかに、使うページがなくなったもの
        bool HasUnused() const { return std::ranges::any_of(open_, Unused); }
        void CloseUnused() { std::erase_if(open_, Unused); }

    private:
        static constexpr size_t kMaxOpen = 3;
        // Windows の部品は、描いたページのデータを、文書を閉じるまで手放さない。1,000ページで 500MB を超えたので、開き直して返す
        static constexpr int kMaxDrawn = 32;
        struct Item {
            std::weak_ptr<const Pdf> key;
            std::unique_ptr<PdfDocument> document;
            int drawn = 0;
        };
        static bool Unused(const Item& item) { return item.key.use_count() <= 1; } // 残りは、文書のストリームが持つ分

        std::vector<Item> open_; // 最近使った順
    };

    void Decode(const Ref& ref, std::unique_lock<std::mutex>& lock, PdfCache& pdfs)
    {
        const std::shared_ptr<Folder> folder = FindFolder(ref.folder->id);
        const Size known = ref.Get().source; // PDF のページは、描く前に調べる
        const Size wanted = DecodeTarget(known.width ? known : area, area, ref.Get().wantReduced), pixels = ref.Get().file->pixels;
        // 縮小版では足りない。先に表示し、元の画像を読んで差し替える(docs/behavior.md 7.4)。
        const bool tooSmall = pixels.width && (pixels.width < wanted.width || pixels.height < wanted.height);
        Size target = tooSmall ? pixels : wanted;
        const uint32_t pdfPage = ref.Info().pdfPage;
        const Size room = area;
        const bool reduced = ref.Get().wantReduced;
        ref.Get().decoding = true;
        ++decoding;
        ++folder->decoding;
        std::shared_ptr<const File> file = ref.Get().file;
        std::shared_ptr<const Picture> picture;
        LoadError error = LoadError::None;
        {
            Charge charge(meter, DecodedBytes(target));
            lock.unlock();
            error = Guard([&] {
                if (file->pdf) {
                    const PdfDocument& document = pdfs.Get(file->pdf);
                    if (!known.width) target = DecodeTarget(document.PageSize(pdfPage), room, reduced);
                    Image image = document.Render(pdfPage, target);
                    Charge drawn(meter, image.ByteCount()); // 大きさが分かる前は、画面いっぱいと見なしていた
                    picture = std::make_shared<const Picture>(std::move(image), std::move(drawn));
                    return;
                }
                Image image = functions.decode(file->bytes, target);
                if (file->original.width) image.sourceSize = file->original;
                picture = std::make_shared<const Picture>(std::move(image), std::move(charge));
            });
            if (file->copy && error != LoadError::None && error != LoadError::OutOfMemory) functions.badCopy(folder->path, (*folder->pages)[ref.page]);
        }
        lock.lock();
        if (!folder->entries) {
            Discard(file);
            Discard(picture);
            return;
        }
        --decoding;
        --folder->decoding;
        Entry& e = ref.Get();
        e.decoding = false;
        if (closed) return;
        if (file->copy && error != LoadError::None && error != LoadError::OutOfMemory) {
            if (file->pdf) return DropPdfCopy(ref);
            e.hasCopy = false; // 複製が壊れていた。保存場所から読み直す
            Discard(e.file);
            return;
        }
        if (error != LoadError::None) return OnFailure(ref, error);
        e.memoryFailures = 0;
        if (file->pdf && e.source != picture->image.sourceSize) {
            e.source = picture->image.sourceSize;
            Post({Event::Kind::Measured, ref.Key(), e.source});
        }
        // 展開中に大きさや計画が変わっていても、ほかに何もなければ、とりあえず使う。
        const bool useful = target == DecodeTarget(e.source, area, e.wantReduced) || !e.picture || (tooSmall && target.width > e.picture->image.size.width);
        if (e.wantDecode && useful) {
            Discard(e.picture);
            e.picture = std::move(picture);
            Post({Event::Kind::Decoded, ref.Key()});
        } else {
            Discard(picture);
        }
        if (tooSmall) {
            e.needOriginal = true;
            Discard(e.file);
        }
        if (!e.wantFile && PictureReady(e, !order.empty() && IsCurrent(ref))) Discard(e.file);
        DropUnwanted(e);
    }

    static void Run(std::shared_ptr<Session> self, Work work, std::shared_ptr<Connection> connection) noexcept
    {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) LogFailure("CoInitializeEx", static_cast<DWORD>(com));
        {
            PdfCache pdfs; // ロックの外で閉じる
            std::unique_lock lock(self->mutex);
            while (!self->closed && !(connection && connection->closed)) {
                if (pdfs.HasUnused()) {
                    lock.unlock();
                    pdfs.CloseUnused();
                    lock.lock();
                    self->wake.notify_all(); // メモリが空いた
                    continue;
                }
                bool waitingForRoom = false;
                const std::optional<Ref> ref = self->Pick(work, connection.get(), waitingForRoom);
                if (!ref) {
                    // 画面が手放した画像の解放は通知されないので、空きを待つ間は定期的に確かめる。
                    if (waitingForRoom) self->wake.wait_for(lock, std::chrono::milliseconds(20));
                    else self->wake.wait(lock);
                    continue;
                }
                bool stay = true;
                if (work == Work::Read) stay = self->Read(*ref, lock);
                else self->Decode(*ref, lock, pdfs);
                self->wake.notify_all();
                if (!stay) break;
            }
        }
        if (SUCCEEDED(com)) CoUninitialize();
        Leave(*self);
    }

    static void Reap(std::shared_ptr<Session> self) noexcept
    {
        std::vector<std::shared_ptr<const void>> items;
        std::unique_lock lock(self->mutex);
        // 入れ替えて使うので、どちらも確保済みにしておく。確保できなければ、1件ずつ解放する。
        try {
            items.reserve(kReserved);
        } catch (const std::bad_alloc&) {
        }
        while (!self->closed) {
            if (self->garbage.empty()) {
                self->reap.wait(lock);
                continue;
            }
            self->reaping = true;
            std::shared_ptr<const void> single;
            if (items.capacity() >= kReserved) {
                items.swap(self->garbage);
            } else {
                single = std::move(self->garbage.back());
                self->garbage.pop_back();
            }
            lock.unlock();
            items.clear();
            single.reset();
            lock.lock();
            self->reaping = false;
            self->wake.notify_all();
        }
        lock.unlock();
        Leave(*self);
    }

    static void Leave(Session& self)
    {
        const std::scoped_lock lock(self.mutex);
        --self.threads;
        self.finished.notify_all();
    }

    // ---- UI スレッド

    void Close()
    {
        {
            const std::scoped_lock lock(mutex);
            closed = true;
            for (const auto& folder : folders) folder->stop.request_stop();
        }
        wake.notify_all();
        reap.notify_all();
    }
    bool WaitForThreads(std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(mutex);
        return finished.wait_for(lock, timeout, [this] { return threads == 0; });
    }
};

Preloader::Preloader(std::function<void()> notify, Functions functions, int decodeThreads)
    : notify_(std::move(notify)), functions_(std::move(functions)), decodeThreads_(decodeThreads > 0 ? decodeThreads : DefaultDecodeThreads()),
      meter_(std::make_shared<Meter>())
{
}

Preloader::~Preloader()
{
    if (!session_) return;
    session_->Close();
    session_->WaitForThreads(std::chrono::milliseconds(800));
}

void Preloader::Clear()
{
    if (!session_) return;
    const std::scoped_lock lock(session_->mutex);
    session_->Remove(session_, [](uint64_t) { return true; });
    session_->events.clear();
    session_->stalled = false;
}

void Preloader::RemoveFolders(std::span<const uint64_t> ids)
{
    if (!session_) return;
    const std::scoped_lock lock(session_->mutex);
    session_->Remove(session_, [ids](uint64_t id) { return std::ranges::binary_search(ids, id); });
}

void Preloader::SetFolder(uint64_t id, std::wstring path, PageList pages, int readThreads, const std::vector<size_t>& previous)
{
    if (!session_) { // 使い始めるまで、スレッドを作らない
        auto session = std::make_shared<Session>();
        session->meter = meter_;
        session->functions = functions_;
        session->notify = notify_;
        session->events.reserve(kReserved);
        session->garbage.reserve(kReserved);
        const std::scoped_lock lock(session->mutex);
        try {
            std::thread(Session::Reap, session).detach();
            ++session->threads;
            for (int i = 0; i < decodeThreads_; ++i) Session::Start(session, Session::Work::Decode, nullptr);
        } catch (...) {
            session->closed = true;
            session->wake.notify_all();
            session->reap.notify_all();
            throw;
        }
        session_ = std::move(session);
    }

    auto folder = std::make_shared<Session::Folder>();
    folder->id = id;
    folder->entries = std::make_shared<std::vector<Session::Entry>>(pages->size());
    folder->pages = std::move(pages);
    const bool pdf = std::ranges::any_of(*folder->pages, [](const PageInfo& page) { return page.pdfPage != 0; });
    const std::wstring name = ConnectionName(path);
    if (functions_.copies) folder->findCopy = functions_.copies(path);
    folder->path = std::move(path);

    Session& s = *session_;
    const std::scoped_lock lock(s.mutex);
    if (pdf && !s.pdfThread) { // PDF を開くまで、スレッドを作らない
        Session::Start(session_, Session::Work::Pdf, nullptr);
        s.pdfThread = true;
    }
    size_t carried = 0;
    if (const std::shared_ptr<Session::Folder> old = previous.empty() ? nullptr : s.FindFolder(id)) {
        for (size_t i = 0; i < std::min(previous.size(), folder->entries->size()); ++i) {
            if (previous[i] >= old->entries->size()) continue;
            const Session::Entry& from = (*old->entries)[previous[i]];
            Session::Entry& to = (*folder->entries)[i];
            to.file = from.file;
            to.picture = from.picture;
            to.source = from.source;
            to.needOriginal = from.needOriginal;
            to.shared = from.shared;
            to.wantFile = from.wantFile;
            to.wantDecode = from.wantDecode;
            to.wantReduced = from.wantReduced;
            carried += to.file || to.picture;
        }
        s.order.reserve(s.order.size() + carried);
    }
    s.Remove(session_, [id](uint64_t other) { return other == id; });
    s.folders.reserve(s.folders.size() + 1);
    const auto existing = std::ranges::find(s.connections, name, &Session::Connection::name);
    if (existing != s.connections.end()) {
        folder->connection = *existing;
        try {
            for (int& count = folder->connection->threads; count < readThreads; ++count) Session::Start(session_, Session::Work::Read, folder->connection);
        } catch (const std::system_error& e) { // 今あるスレッドで続ける
            LogFailure(e.what(), 0);
        }
    } else {
        folder->connection = std::make_shared<Session::Connection>(name);
        folder->connection->threads = std::max(1, readThreads);
        s.connections.push_back(folder->connection);
        try {
            for (int i = 0; i < folder->connection->threads; ++i) Session::Start(session_, Session::Work::Read, folder->connection);
        } catch (...) {
            folder->connection->closed = true;
            s.connections.pop_back();
            s.wake.notify_all();
            throw;
        }
    }
    if (folder->findCopy && !s.copies) {
        auto copies = std::make_shared<Session::Connection>();
        try {
            for (int i = 0; i < kCopyReads; ++i) {
                Session::Start(session_, Session::Work::Read, copies);
                s.copies = copies;
            }
        } catch (const std::system_error& e) { // 1つでも始められれば使う
            LogFailure(e.what(), 0);
        }
    }
    folder->connection->error = LoadError::None;
    ++folder->connection->folders;
    // 引き継いだものを、次の計画で手放せるようにする
    for (size_t i = 0; carried > 0 && i < folder->entries->size(); ++i)
        if ((*folder->entries)[i].file || (*folder->entries)[i].picture) s.order.push_back({folder.get(), i});
    s.folders.push_back(std::move(folder));
}

void Preloader::SetPlan(const Plan& plan, const std::vector<uint64_t>& ids, Size area, uint64_t limit)
{
    if (!session_) return;
    Session& s = *session_;
    std::vector<Session::Ref> order;
    order.reserve(plan.items.size());
    std::vector<Session::Folder*> folders(ids.size());
    {
        const std::scoped_lock lock(s.mutex);
        std::unordered_map<uint64_t, Session::Folder*> known;
        known.reserve(s.folders.size());
        for (const auto& folder : s.folders) known.emplace(folder->id, folder.get());
        for (size_t i = 0; i < ids.size(); ++i)
            if (const auto it = known.find(ids[i]); it != known.end()) folders[i] = it->second;

        for (const Session::Ref& ref : s.order) ref.Get().wantDecode = ref.Get().wantFile = false;
        bool hasCurrent = false;
        for (size_t i = 0; i < plan.items.size(); ++i) {
            const PlanItem& item = plan.items[i];
            Session::Folder* folder = item.folder < folders.size() ? folders[item.folder] : nullptr;
            if (!folder || item.page >= folder->entries->size()) continue;
            if (i == 0) hasCurrent = plan.hasCurrent;
            order.push_back({folder, item.page});
            Session::Entry& e = order.back().Get();
            e.wantDecode = item.decode;
            e.wantFile = item.keepFile;
            e.wantReduced = item.reduced;
            if (!e.hasCopy && !e.file && !e.picture && !e.reading && folder->findCopy && s.copies) e.hasCopy = folder->findCopy((*folder->pages)[item.page]);
            if (limit > s.limit && e.error == LoadError::OutOfMemory) { // 余裕が戻ったので、もう一度試す
                e.error = LoadError::None;
                e.memoryFailures = 0;
            }
        }
        for (const Session::Ref& ref : s.order) s.DropUnwanted(ref.Get());
        s.order.swap(order);
        s.hasCurrent = hasCurrent;
        for (size_t i = 0; i < s.order.size(); ++i) {
            Session::Entry& e = s.order[i].Get();
            if (e.wantFile || !s.PictureReady(e, s.IsCurrent(i))) Session::ShareFile(s.order[i]);
            if (!e.wantFile && s.PictureReady(e, s.IsCurrent(i))) s.Discard(e.file);
        }
        s.firstPending = 0;
        s.area = area;
        s.limit = limit;
        s.recovering = s.recovering || s.stalled;
        s.stalled = false;
    }
    s.wake.notify_all();
}

void Preloader::Retry(PageKey key)
{
    if (!session_) return;
    {
        const std::scoped_lock lock(session_->mutex);
        Session::Entry* e = session_->FindEntry(key);
        if (!e || e->error == LoadError::None) return;
        e->error = LoadError::None;
        e->memoryFailures = 0;
        session_->firstPending = 0;
    }
    session_->wake.notify_all();
}

void Preloader::RetryFolder(uint64_t id)
{
    if (!session_) return;
    {
        const std::scoped_lock lock(session_->mutex);
        const std::shared_ptr<Session::Folder> folder = session_->FindFolder(id);
        if (!folder) return;
        bool failed = std::exchange(folder->connection->error, LoadError::None) != LoadError::None;
        for (Session::Entry& e : *folder->entries) {
            failed |= std::exchange(e.error, LoadError::None) != LoadError::None;
            e.memoryFailures = 0;
        }
        if (!failed) return; // 多数のフォルダーを続けて確かめるとき、そのたびにスレッドを起こさない
        session_->firstPending = 0;
    }
    session_->wake.notify_all();
}

void Preloader::Interrupt(PageKey key)
{
    if (!session_) return;
    std::wstring path;
    PageList pages;
    int threads = 1;
    std::vector<size_t> same;
    {
        const std::scoped_lock lock(session_->mutex);
        const std::shared_ptr<Session::Folder> folder = session_->FindFolder(key.folder);
        if (!folder || key.page >= folder->pages->size()) return;
        path = folder->path;
        pages = folder->pages;
        threads = folder->connection->threads;
        same.resize(pages->size());
        for (size_t i = 0; i < same.size(); ++i) same[i] = i;
    }
    SetFolder(key.folder, std::move(path), pages, threads, same);
    const std::scoped_lock lock(session_->mutex);
    const size_t first = FirstOfFile((*pages)[key.page], key.page), last = first + std::max(1u, (*pages)[key.page].pdfPages);
    for (size_t page = first; page < last; ++page)
        if (Session::Entry* e = session_->FindEntry({key.folder, page}); e && !e->picture && !e->file) e->error = LoadError::Cancelled;
    if (Session::Entry* e = session_->FindEntry(key); e && !e->picture) e->error = LoadError::Cancelled;
}

std::shared_ptr<const Image> Preloader::Find(PageKey key) const
{
    if (!session_) return nullptr;
    const std::scoped_lock lock(session_->mutex);
    const Session::Entry* e = session_->FindEntry(key);
    return e && e->picture ? std::shared_ptr<const Image>(e->picture, &e->picture->image) : nullptr;
}

std::shared_ptr<const FileBytes> Preloader::FindFile(PageKey key) const
{
    if (!session_) return nullptr;
    const std::scoped_lock lock(session_->mutex);
    const Session::Entry* e = session_->FindEntry(key);
    if (e && e->file && (e->file->original.width || e->file->pdf)) return nullptr; // 縮小版は、拡大に使えない
    return e && e->file ? std::shared_ptr<const FileBytes>(e->file, &e->file->bytes) : nullptr;
}

std::shared_ptr<const PdfSource> Preloader::FindPdf(PageKey key) const
{
    if (!session_) return nullptr;
    const std::scoped_lock lock(session_->mutex);
    const Session::Entry* e = session_->FindEntry(key);
    return e && e->file && e->file->pdf ? std::shared_ptr<const PdfSource>(e->file->pdf, &e->file->pdf->source) : nullptr;
}

std::optional<Preloader::Progress> Preloader::ReadProgress(PageKey key) const
{
    if (!session_) return std::nullopt;
    const std::scoped_lock lock(session_->mutex);
    const std::shared_ptr<Session::Folder> folder = session_->FindFolder(key.folder);
    if (!folder || key.page >= folder->pages->size()) return std::nullopt;
    const Session::Ref ref{folder.get(), key.page};
    if (!ref.Info().pdfPage || ref.Info().direct || !ref.Lead().progress) return std::nullopt;
    return Progress{*ref.Lead().progress, ref.Info().bytes};
}

LoadError Preloader::Error(PageKey key) const
{
    if (!session_) return LoadError::None;
    const std::scoped_lock lock(session_->mutex);
    const Session::Entry* e = session_->FindEntry(key);
    return e ? e->error : LoadError::None;
}

std::vector<Preloader::Event> Preloader::TakeEvents()
{
    if (!session_) return {};
    std::vector<Event> taken;
    const std::scoped_lock lock(session_->mutex);
    taken = session_->events; // 元の確保済みの領域は残す
    session_->events.clear();
    return taken;
}
void Preloader::SetExternalBytes(uint64_t bytes)
{
    if (bytes > meter_->external) meter_->Add(bytes - meter_->external);
    else meter_->Remove(meter_->external - bytes);
    meter_->external = bytes;
}

uint64_t Preloader::UsedBytes() const { return meter_->Used(); }
uint64_t Preloader::PeakBytes() const { return meter_->Peak(); }

bool Preloader::Idle() const
{
    if (!session_) return true;
    const std::scoped_lock lock(session_->mutex);
    const Session& s = *session_;
    if (s.reading > 0 || s.decoding > 0 || s.stalled || s.reaping || !s.garbage.empty()) return false;
    for (size_t i = 0; i < s.order.size(); ++i)
        if (!s.Complete(s.order[i].Get(), s.IsCurrent(i)) && !s.Blocked(s.order[i], s.IsCurrent(i))) return false;
    return true;
}

} // namespace iv
