#include "platform/preloader.h"

#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/win_error.h"

#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <new>
#include <optional>
#include <thread>

namespace iv {

namespace {

// 展開中の一時的なメモリが増えすぎないよう、スレッド数を抑える。
constexpr int kMaxDecodeThreads = 8;
// ワーカーが、確保の失敗を気にせずに追加できる件数。計画の件数より十分に大きい。
constexpr size_t kReserved = kMaxPlanItems * 4;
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
    struct File {
        std::vector<uint8_t> bytes;
        Charge charge;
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
    };
    enum class Work { Read, Decode };

    std::wstring folder;
    PageList pages;
    std::shared_ptr<Meter> meter;
    Functions functions;
    std::function<void()> notify;
    std::stop_source stop;

    mutable std::mutex mutex;
    std::condition_variable wake, reap, finished;
    std::vector<Entry> entries;
    std::vector<size_t> order; // 計画の優先順
    size_t firstPending = 0;   // これより前は完了している
    Size area;
    uint64_t limit = 0;
    std::vector<Event> events;
    std::vector<std::shared_ptr<const void>> garbage;
    size_t busy = 0, threads = 0;
    bool closed = false;
    bool stalled = false;    // 確保に失敗し、新しい計画を待っている
    bool recovering = false; // 新しい計画で手放した分の解放を待っている
    bool reaping = false;

    // ---- ここから下は mutex を持って呼ぶ

    bool PictureReady(const Entry& e, bool first) const
    {
        if (!e.picture) return false;
        const Image& image = e.picture->image;
        if (image.size == DecodeTarget(image.sourceSize, area, e.wantReduced)) return true;
        return first && image.size == DecodeTarget(image.sourceSize, area, false); // 表示中の画質は下げない
    }
    bool Complete(const Entry& e, bool first) const
    {
        return e.error != LoadError::None || ((!e.wantDecode || PictureReady(e, first)) && (!e.wantFile || e.file));
    }

    std::optional<size_t> Pick(Work work, bool& waitingForRoom)
    {
        waitingForRoom = false;
        if (stalled || (recovering && (reaping || !garbage.empty()))) return std::nullopt;
        recovering = false;
        while (firstPending < order.size() && Complete(entries[order[firstPending]], firstPending == 0)) ++firstPending;
        uint64_t promised = 0; // 読み込み済みか読み込み中で、これから展開する分
        for (size_t i = firstPending; i < order.size(); ++i) {
            const Entry& e = entries[order[i]];
            const bool first = i == 0;
            if (Complete(e, first)) continue;
            const bool eligible = work == Work::Read ? !e.file && !e.reading && !e.decoding
                                                     : e.file && !e.decoding && e.wantDecode && !PictureReady(e, first);
            if (eligible) {
                // 元ファイルだけで枠が埋まって展開できなくならないよう、展開の分も空いてから読む。
                const uint64_t need = work == Work::Decode ? DecodeBytes(order[i])
                                                           : promised + (*pages)[order[i]].bytes + (e.wantDecode ? DecodeBytes(order[i]) : 0);
                if (first || meter->Used() + need <= limit) return order[i];
                waitingForRoom = true; // 解放が進めば始められる。後ろの小さいものに先を越させない
                if (work == Work::Decode && busy == 0 && garbage.empty() && !reaping) MakeRoom(i);
                return std::nullopt;
            }
            if ((e.file || e.reading) && !e.decoding && e.wantDecode && !PictureReady(e, first)) promised += DecodeBytes(order[i]);
            if (first) return std::nullopt; // 表示中のページができるまで、ほかを始めない
        }
        return std::nullopt;
    }
    // 大きさが分かるまでは、表示領域いっぱいと見なす。
    uint64_t DecodeBytes(size_t page) const
    {
        const Entry& e = entries[page];
        return DecodedBytes(DecodeTarget(e.source.width ? e.source : area, area, e.wantReduced));
    }
    // 計画が変わって枠が足りなくなったとき、後ろの、作り直せるものから手放す。
    void MakeRoom(size_t index)
    {
        for (size_t i = order.size(); i-- > index + 1;) {
            Entry& e = entries[order[i]];
            if (e.picture && !PictureReady(e, false)) return Discard(e.picture);
            if (e.file && !e.wantFile) return Discard(e.file);
        }
    }

    // 解放を専用のスレッドに任せる。
    template <class T>
    void Discard(std::shared_ptr<const T>& item)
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
    }
    void OnFailure(size_t page, LoadError error)
    {
        Entry& e = entries[page];
        if (error == LoadError::OutOfMemory && ++e.memoryFailures < kMaxMemoryFailures) {
            stalled = true;
            Post({Event::Kind::OutOfMemory, page});
            return;
        }
        e.error = error;
        if (error == LoadError::OutOfMemory) Post({Event::Kind::OutOfMemory, page});
        Post({Event::Kind::Failed, page});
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

    void Read(size_t page, std::unique_lock<std::mutex>& lock)
    {
        entries[page].reading = true;
        Charge charge(meter, (*pages)[page].bytes); // 確保する前に数える
        lock.unlock();
        std::shared_ptr<const File> file;
        Size source;
        const LoadError error = Guard([&] {
            std::vector<uint8_t> bytes = functions.read(JoinPath(folder, ToWide((*pages)[page].name)), stop.get_token());
            source = functions.measure(bytes);
            file = std::make_shared<const File>(std::move(bytes), std::move(charge));
        });
        lock.lock();
        Entry& e = entries[page];
        e.reading = false;
        if (closed) return;
        if (error != LoadError::None) return OnFailure(page, error);
        if (e.source != source) {
            e.source = source;
            Post({Event::Kind::Measured, page, source});
        }
        e.file = std::move(file);
        DropUnwanted(e);
    }

    void Decode(size_t page, bool first, std::unique_lock<std::mutex>& lock)
    {
        const Size target = DecodeTarget(entries[page].source, area, entries[page].wantReduced);
        entries[page].decoding = true;
        const std::shared_ptr<const File> file = entries[page].file;
        Charge charge(meter, DecodedBytes(target));
        lock.unlock();
        std::shared_ptr<const Picture> picture;
        const LoadError error = Guard([&] {
            picture = std::make_shared<const Picture>(functions.decode(file->bytes, target), std::move(charge));
        });
        lock.lock();
        Entry& e = entries[page];
        e.decoding = false;
        if (closed) return;
        if (error != LoadError::None) return OnFailure(page, error);
        e.memoryFailures = 0;
        // 展開中に大きさや計画が変わっていても、ほかに何もなければ、とりあえず使う。
        const bool useful = target == DecodeTarget(e.source, area, e.wantReduced) || !e.picture;
        if (e.wantDecode && useful) {
            Discard(e.picture);
            e.picture = std::move(picture);
            Post({Event::Kind::Decoded, page});
        } else {
            Discard(picture);
        }
        if (!e.wantFile && PictureReady(e, first)) Discard(e.file);
        DropUnwanted(e);
    }

    static void Run(std::shared_ptr<Session> self, Work work) noexcept
    {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) LogFailure("CoInitializeEx", static_cast<DWORD>(com));
        {
            std::unique_lock lock(self->mutex);
            while (!self->closed) {
                bool waitingForRoom = false;
                const std::optional<size_t> page = self->Pick(work, waitingForRoom);
                if (!page) {
                    // 画面が手放した画像の解放は通知されないので、空きを待つ間は定期的に確かめる。
                    if (waitingForRoom) self->wake.wait_for(lock, std::chrono::milliseconds(20));
                    else self->wake.wait(lock);
                    continue;
                }
                ++self->busy;
                if (work == Work::Read) self->Read(*page, lock);
                else self->Decode(*page, *page == self->order.front(), lock);
                --self->busy;
                self->wake.notify_all();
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
        }
        stop.request_stop();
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
    session_->Close(); // 残りのメモリは、最後のワーカーが終わるときに解放する
    session_.reset();
}

void Preloader::SetFolder(std::wstring folder, PageList pages, int readThreads)
{
    Clear();
    auto session = std::make_shared<Session>();
    session->folder = std::move(folder);
    session->pages = std::move(pages);
    session->meter = meter_;
    session->functions = functions_;
    session->notify = notify_;
    session->entries.resize(session->pages->size());
    session->events.reserve(kReserved);
    session->garbage.reserve(kReserved);

    const auto start = [&session](auto function, auto... arguments) {
        const std::scoped_lock lock(session->mutex);
        std::thread(function, session, arguments...).detach();
        ++session->threads;
    };
    try {
        start(Session::Reap);
        for (int i = 0; i < std::max(1, readThreads); ++i) start(Session::Run, Session::Work::Read);
        for (int i = 0; i < decodeThreads_; ++i) start(Session::Run, Session::Work::Decode);
    } catch (...) {
        session->Close();
        throw;
    }
    session_ = std::move(session);
}

void Preloader::SetPlan(const std::vector<PlanItem>& items, Size area, uint64_t limit)
{
    if (!session_) return;
    Session& s = *session_;
    std::vector<size_t> order;
    order.reserve(items.size());
    for (const PlanItem& item : items) order.push_back(item.page);
    {
        const std::scoped_lock lock(s.mutex);
        for (const size_t page : s.order) s.entries[page].wantDecode = s.entries[page].wantFile = false;
        for (const PlanItem& item : items) {
            Session::Entry& e = s.entries[item.page];
            e.wantDecode = item.decode;
            e.wantFile = item.keepFile;
            e.wantReduced = item.reduced;
            if (limit > s.limit && e.error == LoadError::OutOfMemory) { // 余裕が戻ったので、もう一度試す
                e.error = LoadError::None;
                e.memoryFailures = 0;
            }
        }
        for (const size_t page : s.order) s.DropUnwanted(s.entries[page]);
        s.order.swap(order);
        for (size_t i = 0; i < s.order.size(); ++i) {
            Session::Entry& e = s.entries[s.order[i]];
            if (!e.wantFile && s.PictureReady(e, i == 0)) s.Discard(e.file);
        }
        s.firstPending = 0;
        s.area = area;
        s.limit = limit;
        s.recovering = s.recovering || s.stalled;
        s.stalled = false;
    }
    s.wake.notify_all();
}

void Preloader::Retry(size_t page)
{
    if (!session_) return;
    {
        const std::scoped_lock lock(session_->mutex);
        Session::Entry& e = session_->entries[page];
        if (e.error == LoadError::None) return;
        e.error = LoadError::None;
        e.memoryFailures = 0;
        session_->firstPending = 0;
    }
    session_->wake.notify_all();
}

std::shared_ptr<const Image> Preloader::Find(size_t page) const
{
    if (!session_) return nullptr;
    const std::scoped_lock lock(session_->mutex);
    const auto& picture = session_->entries[page].picture;
    return picture ? std::shared_ptr<const Image>(picture, &picture->image) : nullptr;
}

std::shared_ptr<const std::vector<uint8_t>> Preloader::FindFile(size_t page) const
{
    if (!session_) return nullptr;
    const std::scoped_lock lock(session_->mutex);
    const auto& file = session_->entries[page].file;
    return file ? std::shared_ptr<const std::vector<uint8_t>>(file, &file->bytes) : nullptr;
}

LoadError Preloader::Error(size_t page) const
{
    if (!session_) return LoadError::None;
    const std::scoped_lock lock(session_->mutex);
    return session_->entries[page].error;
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
    if (s.busy > 0 || s.stalled || s.reaping || !s.garbage.empty()) return false;
    for (size_t i = 0; i < s.order.size(); ++i)
        if (!s.Complete(s.entries[s.order[i]], i == 0)) return false;
    return true;
}

} // namespace iv
