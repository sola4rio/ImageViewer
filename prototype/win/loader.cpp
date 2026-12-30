#include "loader.h"

#include <shlwapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <new>

namespace proto {

Loader::Loader(std::vector<Folder> folders, unsigned threads, Callbacks callbacks)
    : folders_(std::move(folders)), callbacks_(std::move(callbacks))
{
    size_t total = 0;
    for (const Folder& f : folders_) {
        firstIndex_.push_back(total);
        total += f.pages.size();
    }
    sizeKnown_.resize(total);
    for (unsigned i = 0; i < std::max(1u, threads); ++i) threads_.emplace_back([this] { Work(); });
    reaper_ = std::thread([this] { Reap(); });
}

Loader::~Loader()
{
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    work_.notify_all();
    reap_.notify_all();
    for (auto& t : threads_) t.join();
    reaper_.join();
}

bool Loader::Satisfied(const Entry& e) const
{
    if (e.failed) return true;
    const bool imageOk = !e.wantDecode || (e.image && e.imageGeneration == sizeGeneration_ && (e.wantReduced || !e.image->reduced));
    return imageOk && (!e.wantRaw || e.raw);
}

void Loader::Discard(std::shared_ptr<const void> p)
{
    // 大きなメモリの解放は遅いので、UI スレッドでは行わない。
    if (!p) return;
    garbage_.push_back(std::move(p));
    reap_.notify_one();
}

uint64_t Loader::SetPlan(std::vector<PlanItem> plan, uint32_t maxWidth, uint32_t maxHeight)
{
    uint64_t generation = 0;
    {
        std::lock_guard lock(mutex_);
        generation = ++planGeneration_;
        if (maxWidth != maxWidth_ || maxHeight != maxHeight_) {
            maxWidth_ = maxWidth;
            maxHeight_ = maxHeight;
            ++sizeGeneration_;
        }
        for (auto& [key, e] : entries_) e.wantDecode = e.wantRaw = e.wantReduced = false;
        order_.clear();
        order_.reserve(plan.size());
        for (const PlanItem& item : plan) {
            const uint64_t key = MakeKey(item.folder, item.page);
            Entry& e = entries_[key];
            e.wantDecode = item.decode;
            e.wantReduced = item.reduced;
            // PDF は文書を直接開くため、元ファイルをメモリに持たない(試作の簡略化)。
            e.wantRaw = item.keepRaw && folders_[item.folder].pages[item.page].pdfPage < 0;
            // どちらも不要なら下の整理で消えるので、処理順にも入れない。
            if (e.wantDecode || e.wantRaw) order_.push_back(key);
        }
        for (auto it = entries_.begin(); it != entries_.end();) {
            Entry& e = it->second;
            // 半分の大きさで足りるなら、本来の大きさの画像も手放す。表示中のページだけは描き直しを避けて残す。
            const bool tooLarge = e.wantReduced && e.image && !e.image->reduced && !order_.empty() && it->first != order_.front();
            if ((!e.wantDecode || tooLarge) && e.image) {
                stats_.decodedBytes -= e.image->ByteCount();
                Discard(std::move(e.image));
                e.image.reset();
            }
            if (!e.wantRaw && e.raw) {
                stats_.rawBytes -= e.raw->size;
                Discard(std::move(e.raw));
                e.raw.reset();
            }
            it = !e.wantDecode && !e.wantRaw && !e.busy ? entries_.erase(it) : std::next(it);
        }
        cursor_ = 0;
        stalled_ = false;
        if (garbage_.empty() && !reaping_) recovering_ = false;
    }
    work_.notify_all();
    reap_.notify_one();
    return generation;
}

std::shared_ptr<const Image> Loader::Find(uint64_t key) const
{
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : it->second.image;
}

bool Loader::Failed(uint64_t key) const
{
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(key);
    return it != entries_.end() && it->second.failed;
}

std::vector<Loader::Measured> Loader::TakeMeasured()
{
    std::lock_guard lock(mutex_);
    auto result = std::move(measured_);
    measured_.clear();
    return result;
}

void Loader::Dump() const
{
    std::lock_guard lock(mutex_);
    printf("plan %llu: items %zu, cursor %zu, busy %zu, stalled %d, recovering %d, reaping %d, garbage %zu, measured %zu, decodes %llu\n",
           planGeneration_, order_.size(), cursor_, busy_, stalled_, recovering_, reaping_, garbage_.size(), measured_.size(), stats_.decodes);
    int shown = 0;
    for (const uint64_t key : order_) {
        const Entry& e = entries_.at(key);
        if (Satisfied(e) || ++shown > 5) continue;
        printf("  waiting %llu/%llu: decode %d reduced %d raw %d busy %d, has raw %d image %d (reduced %d)\n", key >> 32, key & 0xffffffff, e.wantDecode,
               e.wantReduced, e.wantRaw, e.busy, e.raw != nullptr, e.image != nullptr, e.image ? e.image->reduced : 0);
    }
}

LoaderStats Loader::Stats() const
{
    std::lock_guard lock(mutex_);
    return stats_;
}

bool Loader::WaitIdle(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex_);
    return idle_.wait_for(lock, timeout, [this] {
        return busy_ == 0 && garbage_.empty() && !reaping_ && measured_.empty() &&
               std::all_of(order_.begin(), order_.end(), [this](uint64_t key) { return Satisfied(entries_.at(key)); });
    });
}

void Loader::Reap()
{
    std::unique_lock lock(mutex_);
    for (;;) {
        reap_.wait(lock, [this] { return stop_ || !garbage_.empty(); });
        if (garbage_.empty()) return;
        auto batch = std::move(garbage_);
        garbage_.clear();
        reaping_ = true;
        lock.unlock();
        batch.clear();
        lock.lock();
        reaping_ = false;
        if (recovering_ && garbage_.empty()) {
            recovering_ = false;
            work_.notify_all();
        }
        idle_.notify_all();
    }
}

void Loader::Work()
{
    ComInit com;
    Decoder decoder;
    std::unique_lock lock(mutex_);
    for (;;) {
        uint64_t key = 0;
        bool found = false;
        for (; !stalled_ && !recovering_ && cursor_ < order_.size(); ++cursor_) {
            const Entry& e = entries_.at(order_[cursor_]);
            if (!e.busy && !Satisfied(e)) {
                key = order_[cursor_++];
                found = true;
                break;
            }
        }
        if (!found) {
            if (busy_ == 0) idle_.notify_all();
            if (stop_) return;
            work_.wait(lock);
            if (stop_) return;
            continue;
        }

        Entry& entry = entries_.at(key); // busy の間は消されない
        entry.busy = true;
        ++busy_;
        auto raw = entry.raw;
        const bool reduced = entry.wantReduced;
        const bool needImage = entry.wantDecode && !(entry.image && entry.imageGeneration == sizeGeneration_ && (reduced || !entry.image->reduced));
        const size_t pageIndex = firstIndex_[key >> 32] + (key & 0xffffffff);
        const bool needSize = !sizeKnown_[pageIndex];
        Extent extent;
        const uint64_t plan = planGeneration_;
        const uint32_t width = maxWidth_, height = maxHeight_, generation = sizeGeneration_;
        const PageSource& source = folders_[key >> 32].pages[key & 0xffffffff];
        lock.unlock();

        std::shared_ptr<const Image> image;
        bool failed = false, outOfMemory = false;
        try {
            if (source.pdfPage >= 0) {
                image = std::make_shared<const Image>(
                    RenderPdfPage(decoder, source.path, static_cast<uint32_t>(source.pdfPage), width, height, reduced));
            } else {
                if (!raw) raw = std::make_shared<const Bytes>(ReadWholeFile(source.path));
                if (needSize) extent = decoder.Measure(raw->data.get(), raw->size);
                if (needImage)
                    image = std::make_shared<const Image>(decoder.Decode(raw->data.get(), raw->size, width, height, DecodeMode::Transform, reduced));
            }
        } catch (const std::bad_alloc&) {
            outOfMemory = true;
        } catch (const std::exception&) {
            failed = true;
        }

        lock.lock();
        --busy_;
        entry.busy = false;
        entry.failed = failed;
        if (failed) ++stats_.failures;
        bool notifySize = false;
        if (extent.width && !sizeKnown_[pageIndex]) {
            sizeKnown_[pageIndex] = true;
            notifySize = measured_.empty();
            measured_.push_back({key, extent});
        }
        bool stored = false;
        if (image) {
            ++stats_.decodes;
            if (!entry.wantDecode) ++stats_.discarded;
        }
        if (entry.wantRaw && raw && !entry.raw) {
            stats_.rawBytes += raw->size;
            entry.raw = std::move(raw);
        }
        if (entry.wantDecode && image && generation == sizeGeneration_) {
            if (entry.image) {
                stats_.decodedBytes -= entry.image->ByteCount();
                Discard(std::move(entry.image));
            }
            stats_.decodedBytes += image->ByteCount();
            entry.image = std::move(image);
            entry.imageGeneration = generation;
            stored = true;
        }
        const bool wanted = entry.wantDecode || entry.wantRaw;
        // 処理中に計画が変わり、まだ足りないものがあれば、もう一度探す。
        if (wanted && !Satisfied(entry) && (!outOfMemory || plan != planGeneration_)) cursor_ = 0;
        if (!wanted) entries_.erase(key);

        if (notifySize) {
            lock.unlock();
            callbacks_.measured();
            lock.lock();
        }
        if (outOfMemory) {
            ++stats_.outOfMemory;
            if (plan == planGeneration_) stalled_ = recovering_ = true; // 新しい計画が届くまで、全スレッドで確保を試みない
            lock.unlock();
            image.reset();
            raw.reset();
            callbacks_.outOfMemory(plan); // 上限を下げた計画が設定されるのを待つ
            lock.lock();
        } else if (stored || failed) {
            lock.unlock();
            image.reset();
            raw.reset();
            callbacks_.decoded(key);
            lock.lock();
        }
    }
}

namespace {

bool HasExtension(const wchar_t* name, std::initializer_list<const wchar_t*> extensions)
{
    const wchar_t* ext = PathFindExtensionW(name);
    return std::any_of(extensions.begin(), extensions.end(), [&](const wchar_t* e) { return _wcsicmp(ext, e) == 0; });
}

struct FindCloser {
    using pointer = HANDLE;
    void operator()(HANDLE h) const { if (h != INVALID_HANDLE_VALUE) FindClose(h); }
};

struct Found { std::wstring name; uint64_t size; bool directory; };

std::vector<Found> List(const std::wstring& directory)
{
    WIN32_FIND_DATAW data{};
    std::unique_ptr<HANDLE, FindCloser> find(FindFirstFileExW((directory + L"\\*").c_str(), FindExInfoBasic, &data,
                                                              FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
    if (find.get() == INVALID_HANDLE_VALUE) Check(HRESULT_FROM_WIN32(GetLastError()), "FindFirstFileExW");
    std::vector<Found> result;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        result.push_back({name, (uint64_t{data.nFileSizeHigh} << 32) | data.nFileSizeLow,
                          (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
    } while (FindNextFileW(find.get(), &data));
    if (const DWORD error = GetLastError(); error != ERROR_NO_MORE_FILES)
        Check(HRESULT_FROM_WIN32(error), "FindNextFileW");
    std::sort(result.begin(), result.end(),
              [](const Found& a, const Found& b) { return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0; });
    return result;
}

Folder MakeFolder(const std::wstring& path, const std::vector<Found>& files)
{
    Folder folder;
    folder.name = PathFindFileNameW(path.c_str());
    for (const Found& f : files) {
        if (f.directory) continue;
        const std::wstring full = path + L"\\" + f.name;
        if (HasExtension(f.name.c_str(), {L".jpg", L".jpeg", L".png", L".bmp", L".gif", L".tif", L".tiff"})) {
            folder.pages.push_back({full, f.size, -1});
        } else if (HasExtension(f.name.c_str(), {L".pdf"})) {
            const uint32_t count = PdfPageCount(full);
            for (uint32_t i = 0; i < count; ++i) folder.pages.push_back({full, 0, i});
        }
    }
    return folder;
}

} // namespace

std::vector<Folder> EnumerateFolders(const std::wstring& root)
{
    std::vector<Folder> result;
    const auto top = List(root);
    if (auto folder = MakeFolder(root, top); !folder.pages.empty()) {
        result.push_back(std::move(folder));
        return result;
    }
    for (const Found& f : top) {
        if (!f.directory) continue;
        const std::wstring path = root + L"\\" + f.name;
        if (auto folder = MakeFolder(path, List(path)); !folder.pages.empty()) result.push_back(std::move(folder));
    }
    return result;
}

} // namespace proto
