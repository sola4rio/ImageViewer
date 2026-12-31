#include "platform/pdf_document.h"

#include "core/page_list.h"
#include "platform/folder_reader.h"
#include "platform/latest_runner.h"
#include "platform/win_error.h"

#include <shcore.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <new>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace iv {

namespace {

namespace pdf = winrt::Windows::Data::Pdf;
namespace streams = winrt::Windows::Storage::Streams;

constexpr uint32_t kLongSide = 16384; // 拡大用の画像の一辺の上限と同じ
constexpr uint64_t kBlock = 64 << 10;
constexpr size_t kMaxBlocks = 64;
constexpr size_t kWorkMemory = 16 << 20; // 部品が、文書を開くときと、描くたびに使う量の目安
constexpr size_t kDrawCopies = 6;        // 描くときに使う量。描いた画像の何枚分か(測定値は約5枚分)
[[noreturn]] void Fail(const char* api, HRESULT hr)
{
    // STG_E_INSUFFICIENTMEMORY は、描いた結果を書き込むメモリが足りないとき
    if (hr == E_OUTOFMEMORY || hr == STG_E_INSUFFICIENTMEMORY || hr == HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY) ||
        hr == HRESULT_FROM_WIN32(ERROR_COMMITMENT_LIMIT))
        throw std::bad_alloc();
    LogFailure(api, static_cast<DWORD>(hr));
    const bool password = hr == HRESULT_FROM_WIN32(ERROR_WRONG_PASSWORD) || hr == HRESULT_FROM_WIN32(ERROR_INVALID_PASSWORD);
    throw LoadFailure(password ? LoadError::PasswordNeeded : LoadError::BadPdf, api);
}

void Check(HRESULT hr, const char* api)
{
    if (FAILED(hr)) Fail(api, hr);
}

// C++/WinRT の例外を、利用者に示せる理由に変える
template <class Function>
auto Call(const char* api, Function&& function)
{
    try {
        return function();
    } catch (const winrt::hresult_error& e) {
        Fail(api, e.code());
    }
}

// C++/WinRT は、一度使った部品の生成元を使い回す。COM が途中で終わると不正な参照になるので、PDF を使い始めたら、終了まで維持する。
// これにより、COM を初期化していないスレッドからも使える。
std::atomic<bool> used = false;

void KeepCom()
{
    used = true;
    static const HRESULT result = [] {
        CO_MTA_USAGE_COOKIE cookie{};
        return CoIncrementMTAUsage(&cookie);
    }();
    Check(result, "CoIncrementMTAUsage");
}

// 部品は、処理の途中でメモリが足りなくなると、部品のスレッドで異常終了することがある。こちらでは受け止められないので、足りるかを先に確かめる。
// 確かめた後にほかの処理が使うこともあるので、完全には防げない。
void RequireMemory(size_t bytes)
{
    void* memory = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory) throw std::bad_alloc();
    VirtualFree(memory, 0, MEM_RELEASE);
}

UniqueHandle Open(const std::wstring& path, uint64_t& size){
    const auto fail = [&path](const char* api, DWORD code) {
        LogFailure(api, code, path.c_str());
        throw LoadFailure(ClassifyError(code, GetLocationKind(path)), api);
    };
    UniqueHandle file(CreateFileW(ExtendedPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, 0, nullptr));
    if (!file) fail("CreateFileW", GetLastError());
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.Get(), &length)) fail("GetFileSizeEx", GetLastError());
    size = static_cast<uint64_t>(length.QuadPart);
    return file;
}

// ファイルの現在位置を使わないので、複数のスレッドから同時に読める
HRESULT ReadAt(HANDLE file, uint64_t offset, void* buffer, DWORD wanted, DWORD& read)
{
    OVERLAPPED position{};
    position.Offset = static_cast<DWORD>(offset);
    position.OffsetHigh = static_cast<DWORD>(offset >> 32);
    read = 0;
    if (ReadFile(file, buffer, wanted, &read, &position)) return S_OK;
    const DWORD code = GetLastError();
    return code == ERROR_HANDLE_EOF ? S_OK : HRESULT_FROM_WIN32(code);
}

// Windows の部品へ渡す、読み取り専用のストリーム。Source は size と、HRESULT Read(offset, buffer, wanted, read) を持つ
template <class Source>
class ReadOnlyStream : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IStream, Microsoft::WRL::FtmBase> {
public:
    explicit ReadOnlyStream(std::shared_ptr<Source> source) : source_(std::move(source)) {}

    IFACEMETHODIMP Read(void* buffer, ULONG wanted, ULONG* read) override
    {
        const std::scoped_lock lock(mutex_);
        const uint64_t left = position_ < source_->size ? source_->size - position_ : 0;
        DWORD done = 0;
        const HRESULT hr = left == 0 ? S_OK : source_->Read(position_, buffer, static_cast<DWORD>(std::min<uint64_t>(wanted, left)), done);
        position_ += done;
        if (read) *read = done;
        return FAILED(hr) ? hr : done == wanted ? S_OK : S_FALSE;
    }
    IFACEMETHODIMP Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* position) override
    {
        const std::scoped_lock lock(mutex_);
        const uint64_t base = origin == STREAM_SEEK_CUR ? position_ : origin == STREAM_SEEK_END ? source_->size : 0;
        const int64_t next = static_cast<int64_t>(base) + move.QuadPart; // 大きさは int64_t に収まる
        if (origin > STREAM_SEEK_END || next < 0) return STG_E_INVALIDFUNCTION;
        position_ = static_cast<uint64_t>(next);
        if (position) position->QuadPart = position_;
        return S_OK;
    }
    IFACEMETHODIMP Stat(STATSTG* stat, DWORD) override
    {
        if (!stat) return STG_E_INVALIDPOINTER;
        *stat = {};
        stat->type = STGTY_STREAM;
        stat->cbSize.QuadPart = source_->size;
        return S_OK;
    }
    IFACEMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    IFACEMETHODIMP SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    IFACEMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    IFACEMETHODIMP Commit(DWORD) override { return S_OK; }
    IFACEMETHODIMP Revert() override { return S_OK; }
    IFACEMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    IFACEMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    IFACEMETHODIMP Clone(IStream**) override { return E_NOTIMPL; }

private:
    const std::shared_ptr<Source> source_;
    std::mutex mutex_;
    uint64_t position_ = 0;
};

// 部品が文書より長くストリームを持っていても、中身は残る
struct WholeSource {
    std::shared_ptr<const PdfSource> pdf;
    uint64_t size = 0;

    HRESULT Read(uint64_t offset, void* buffer, DWORD wanted, DWORD& read) const
    {
        if (pdf->file) return ReadAt(pdf->file.Get(), offset, buffer, wanted, read);
        std::copy_n(pdf->bytes.data() + offset, wanted, static_cast<uint8_t*>(buffer));
        read = wanted;
        return S_OK;
    }
};

// ページ数を調べる間だけ使う。部品は細かく何度も読むので、まとめて読んでおく。読み込みは、部品のスレッドで中止できる。
struct CountingSource {
    UniqueHandle file;
    uint64_t size = 0;
    std::stop_token stop;
    std::map<uint64_t, std::vector<uint8_t>> blocks; // kBlock ごとの番号
    std::atomic<DWORD> error = ERROR_SUCCESS;        // 部品は読み込みの失敗を区別しないので、ここに残す

    HRESULT Read(uint64_t offset, void* buffer, DWORD wanted, DWORD& read)
    try {
        auto* out = static_cast<uint8_t*>(buffer);
        while (read < wanted) {
            const uint64_t at = offset + read, skip = at % kBlock;
            const std::vector<uint8_t>& block = Block(at / kBlock);
            if (skip >= block.size()) return error == ERROR_SUCCESS ? S_OK : STG_E_READFAULT; // 失敗か、読んでいる間に短くなった
            const auto count = static_cast<DWORD>(std::min<uint64_t>(wanted - read, block.size() - skip));
            std::copy_n(block.data() + skip, count, out + read);
            read += count;
        }
        return S_OK;
    } catch (const std::exception&) { // 部品へ例外を出さない
        error = ERROR_NOT_ENOUGH_MEMORY;
        return E_OUTOFMEMORY;
    }

private:
    const std::vector<uint8_t>& Block(uint64_t index)
    {
        if (const auto it = blocks.find(index); it != blocks.end()) return it->second;
        if (blocks.size() >= kMaxBlocks) blocks.clear();
        std::vector<uint8_t> block(static_cast<size_t>(std::min(kBlock, size - index * kBlock)));
        const IoCancelScope cancel(stop);
        DWORD done = 0;
        const HRESULT hr = stop.stop_requested() ? HRESULT_FROM_WIN32(ERROR_OPERATION_ABORTED)
                                                 : ReadAt(file.Get(), index * kBlock, block.data(), static_cast<DWORD>(block.size()), done);
        if (FAILED(hr)) {
            error = static_cast<DWORD>(HRESULT_CODE(hr));
            blocks.erase(index);
            static const std::vector<uint8_t> none;
            return none;
        }
        block.resize(done);
        return blocks.emplace(index, std::move(block)).first->second;
    }
};

template <class Source>
pdf::PdfDocument OpenDocument(std::shared_ptr<Source> source)
{
    const auto stream = Microsoft::WRL::Make<ReadOnlyStream<Source>>(std::move(source));
    if (!stream) throw std::bad_alloc();
    RequireMemory(kWorkMemory);
    streams::IRandomAccessStream random{nullptr};
    winrt::check_hresult(CreateRandomAccessStreamOverStream(stream.Get(), BSOS_DEFAULT, winrt::guid_of<streams::IRandomAccessStream>(), winrt::put_abi(random)));
    return pdf::PdfDocument::LoadFromStreamAsync(random).get();
}

} // namespace

void EndProcessAfterPdf(int code) noexcept
{
    if (used) TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
}

struct PdfDocument::Impl {
    pdf::PdfDocument document{nullptr};
};

PdfSource PdfFromBytes(FileBytes bytes)
{
    PdfSource source;
    source.size = bytes.size();
    source.bytes = std::move(bytes);
    return source;
}

PdfSource OpenPdfFile(const std::wstring& path)
{
    PdfSource source;
    source.file = Open(path, source.size);
    return source;
}

PdfSource LoadPdf(const std::wstring& path, bool direct, const std::stop_token& stop)
{
    return direct ? OpenPdfFile(path) : PdfFromBytes(ReadImageFile(path, stop));
}

PdfDocument::PdfDocument(std::shared_ptr<const PdfSource> source) : impl_(std::make_unique<Impl>())
{
    if (source->size == 0) throw LoadFailure(LoadError::BadPdf, "PdfDocument: empty file");
    KeepCom();
    const uint64_t size = source->size;
    Call("PdfDocument.LoadFromStreamAsync", [&] { impl_->document = OpenDocument(std::make_shared<WholeSource>(WholeSource{std::move(source), size})); });
}

PdfDocument::~PdfDocument() = default;

uint32_t PdfDocument::PageCount() const
{
    return Call("PdfDocument.PageCount", [&] { return impl_->document.PageCount(); });
}

Size PdfDocument::PageSize(uint32_t page) const
{
    return Call("PdfPage.Size", [&] {
        const auto size = impl_->document.GetPage(page - 1).Size();
        if (!(size.Width > 0) || !(size.Height > 0)) throw LoadFailure(LoadError::BadPdf, "PdfPage.Size: empty");
        const double scale = kLongSide / std::max<double>(size.Width, size.Height);
        const auto side = [scale](double length) { return std::clamp(static_cast<uint32_t>(std::lround(length * scale)), 1u, kLongSide); };
        return Size{side(size.Width), side(size.Height)};
    });
}

Image PdfDocument::Render(uint32_t page, Size target) const
{
    Image image;
    image.sourceSize = PageSize(page);
    image.size = target;
    if (target.width == 0 || target.height == 0 || image.ByteCount() > UINT32_MAX) throw LoadFailure(LoadError::TooLarge, "PdfDocument::Render: size");

    RequireMemory(static_cast<size_t>(image.ByteCount()) * kDrawCopies + kWorkMemory);

    // 無圧縮で受け取る。PNG(既定)より速い
    streams::InMemoryRandomAccessStream output{nullptr};
    Call("PdfPage.RenderToStreamAsync", [&] {
        output = streams::InMemoryRandomAccessStream();
        pdf::PdfPageRenderOptions options;
        options.DestinationWidth(target.width);
        options.DestinationHeight(target.height);
        options.IsIgnoringHighContrast(true); // 画像と同じく、元の色で見せる
        options.BitmapEncoderId(winrt::Windows::Graphics::Imaging::BitmapEncoder::BmpEncoderId());
        impl_->document.GetPage(page - 1).RenderToStreamAsync(output, options).get();
        output.Seek(0);
    });

    ComPtr<IStream> stream;
    Check(CreateStreamOverRandomAccessStream(winrt::get_unknown(output), IID_PPV_ARGS(&stream)), "CreateStreamOverRandomAccessStream");
    ComPtr<IWICImagingFactory> factory;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "CoCreateInstance(WICImagingFactory)");
    ComPtr<IWICBitmapDecoder> decoder;
    Check(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder), "CreateDecoderFromStream(pdf)");
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(decoder->GetFrame(0, &frame), "GetFrame(pdf)");
    ComPtr<IWICBitmapSource> source = frame;
    Size drawn;
    Check(frame->GetSize(&drawn.width, &drawn.height), "GetSize(pdf)");
    if (drawn != target) {
        ComPtr<IWICBitmapScaler> scaler;
        Check(factory->CreateBitmapScaler(&scaler), "CreateBitmapScaler(pdf)");
        Check(scaler->Initialize(source.Get(), target.width, target.height, WICBitmapInterpolationModeFant), "IWICBitmapScaler::Initialize(pdf)");
        source = scaler;
    }
    ComPtr<IWICFormatConverter> converter;
    Check(factory->CreateFormatConverter(&converter), "CreateFormatConverter(pdf)");
    Check(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom), "IWICFormatConverter::Initialize(pdf)");
    image.pixels = std::make_unique_for_overwrite<uint8_t[]>(static_cast<size_t>(image.ByteCount()));
    Check(converter->CopyPixels(nullptr, image.Stride(), static_cast<UINT>(image.ByteCount()), image.pixels.get()), "CopyPixels(pdf)");
    return image;
}

uint32_t CountPdfPages(const std::wstring& path, const std::stop_token& stop)
{
    const auto source = std::make_shared<CountingSource>();
    source->stop = stop;
    {
        const IoCancelScope cancel(stop);
        if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "CountPdfPages: stopped");
        source->file = Open(path, source->size);
    }
    if (source->size == 0) throw LoadFailure(LoadError::BadPdf, "CountPdfPages: empty file");
    KeepCom();

    uint32_t count = 0;
    HRESULT failure = S_OK;
    try {
        count = OpenDocument(source).PageCount();
    } catch (const winrt::hresult_error& e) {
        failure = e.code();
    }
    if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "CountPdfPages: stopped");
    if (const DWORD code = source->error; code != ERROR_SUCCESS) { // 開けていても、中身を確かめられていない
        LogFailure("ReadFile", code, path.c_str());
        const LoadError reason = ClassifyError(code, GetLocationKind(path));
        if (reason == LoadError::OutOfMemory) throw std::bad_alloc();
        throw LoadFailure(reason, "ReadFile");
    }
    if (FAILED(failure)) Fail("PdfDocument.LoadFromStreamAsync(count)", failure);
    if (count == 0) throw LoadFailure(LoadError::BadPdf, "CountPdfPages: no pages");
    if (count > kMaxPdfPages) throw LoadFailure(LoadError::TooLarge, "CountPdfPages: pages");
    return count;
}

} // namespace iv
