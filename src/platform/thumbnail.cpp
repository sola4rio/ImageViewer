#include "platform/thumbnail.h"

#include "platform/win_error.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <mutex>
#include <new>

using Microsoft::WRL::ComPtr;

namespace iv {

namespace {

void Check(HRESULT hr, const char* api)
{
    if (SUCCEEDED(hr)) return;
    LogFailure(api, static_cast<DWORD>(hr));
    if (hr == E_OUTOFMEMORY) throw std::bad_alloc();
    throw LoadFailure(LoadError::BadImage, api);
}

} // namespace

Image MakeThumbnail(const Image& image, Size area, uint32_t background)
{
    Image result;
    result.sourceSize = image.sourceSize;
    result.size = Fit(image.size, area);
    result.pixels = std::make_unique_for_overwrite<uint8_t[]>(static_cast<size_t>(result.ByteCount()));
    if (image.ByteCount() > UINT32_MAX) throw LoadFailure(LoadError::TooLarge, "MakeThumbnail");

    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "CoCreateInstance(WICImagingFactory)");
    ComPtr<IWICBitmap> bitmap;
    Check(factory->CreateBitmapFromMemory(image.size.width, image.size.height, GUID_WICPixelFormat32bppPBGRA, image.Stride(),
                                          static_cast<UINT>(image.ByteCount()), image.pixels.get(), &bitmap),
          "CreateBitmapFromMemory");
    ComPtr<IWICBitmapScaler> scaler;
    Check(factory->CreateBitmapScaler(&scaler), "CreateBitmapScaler");
    Check(scaler->Initialize(bitmap.Get(), result.size.width, result.size.height, WICBitmapInterpolationModeFant), "IWICBitmapScaler::Initialize");
    Check(scaler->CopyPixels(nullptr, result.Stride(), static_cast<UINT>(result.ByteCount()), result.pixels.get()), "IWICBitmapScaler::CopyPixels");

    for (uint64_t i = 0; i < result.ByteCount(); i += 4) {
        uint8_t* pixel = result.pixels.get() + i;
        const uint32_t rest = 255u - pixel[3];
        if (rest == 0) continue;
        for (int channel = 0; channel < 3; ++channel) {
            const uint32_t value = pixel[channel] + ((background >> (8 * channel)) & 0xFF) * rest / 255;
            pixel[channel] = static_cast<uint8_t>(value > 255 ? 255 : value);
        }
        pixel[3] = 255;
    }
    return result;
}

struct ThumbnailCache::Mailbox {
    struct Finished {
        uint64_t folder = 0, request = 0;
        ImagePtr image;
    };
    std::mutex mutex;
    std::function<void()> notify;
    std::vector<Finished> finished;
};

ThumbnailCache::ThumbnailCache(std::function<void()> notify, uint32_t background) : mailbox_(std::make_shared<Mailbox>()), background_(background)
{
    mailbox_->notify = std::move(notify);
}

ThumbnailCache::~ThumbnailCache() = default;

void ThumbnailCache::Update(const std::vector<PageKey>& wanted, Size area, const std::function<ImagePtr(PageKey)>& source)
{
    std::unordered_map<uint64_t, Entry> next;
    next.reserve(wanted.size());
    for (const PageKey& page : wanted)
        if (const auto it = entries_.find(page.folder); it != entries_.end()) next.emplace(page.folder, it->second);
    for (const auto& [folder, entry] : entries_)
        if (!next.contains(folder)) runner_.Cancel(folder);
    entries_ = std::move(next);

    for (const PageKey& page : wanted) {
        Entry& entry = entries_[page.folder];
        if (entry.request && entry.page == page && entry.area == area) continue; // 作り終えたか、作っている
        ImagePtr image = source(page);
        if (!image) continue;
        const uint64_t request = ++lastRequest_;
        runner_.Submit({page.folder, L"", false, [mailbox = mailbox_, image = std::move(image), page, area, request, background = background_](const std::stop_token&) {
            Mailbox::Finished result{page.folder, request};
            try {
                result.image = std::make_shared<const Image>(MakeThumbnail(*image, area, background));
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0); // このタイルは、画像なしで表示する
            }
            const std::scoped_lock lock(mailbox->mutex);
            mailbox->finished.push_back(std::move(result));
            if (mailbox->finished.size() == 1) mailbox->notify();
        }});
        entry.page = page;
        entry.area = area;
        entry.request = request;
    }
}

void ThumbnailCache::Invalidate(uint64_t folder)
{
    if (const auto it = entries_.find(folder); it != entries_.end()) it->second.request = 0;
}

std::vector<uint64_t> ThumbnailCache::TakeFinished()
{
    std::vector<Mailbox::Finished> finished;
    {
        const std::scoped_lock lock(mailbox_->mutex);
        finished.swap(mailbox_->finished);
    }
    std::vector<uint64_t> folders;
    folders.reserve(finished.size());
    for (Mailbox::Finished& item : finished) {
        const auto it = entries_.find(item.folder);
        if (it == entries_.end() || it->second.request != item.request || !item.image) continue;
        it->second.image = std::move(item.image);
        folders.push_back(item.folder);
    }
    return folders;
}

ThumbnailCache::ImagePtr ThumbnailCache::Find(uint64_t folder) const
{
    const auto it = entries_.find(folder);
    return it == entries_.end() ? nullptr : it->second.image;
}

uint64_t ThumbnailCache::Bytes() const
{
    uint64_t bytes = 0;
    for (const auto& [folder, entry] : entries_)
        if (entry.image) bytes += entry.image->ByteCount();
    return bytes;
}

} // namespace iv
