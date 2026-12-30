#include "decode.h"

#include <algorithm>

#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>

namespace proto {

namespace {

using winrt::Windows::Data::Pdf::PdfDocument;

PdfDocument Open(const std::wstring& path)
{
    const auto file = winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(path).get();
    return PdfDocument::LoadFromFileAsync(file).get();
}

struct PdfCache {
    std::wstring path;
    PdfDocument document{nullptr};
};

template <class F>
auto Translate(F&& body)
{
    try {
        return body();
    } catch (const winrt::hresult_error& e) {
        Check(e.code(), "Windows.Data.Pdf");
        throw;
    }
}

} // namespace

uint32_t PdfPageCount(const std::wstring& path)
{
    return Translate([&] { return Open(path).PageCount(); });
}

Image RenderPdfPage(Decoder& decoder, const std::wstring& path, uint32_t page, uint32_t maxWidth, uint32_t maxHeight, bool reduced)
{
    return Translate([&] {
        // 直前に使った文書を保持し、ページごとに開き直さない。
        auto cache = std::static_pointer_cast<PdfCache>(decoder.pdfCache);
        if (!cache || cache->path != path) {
            cache = std::make_shared<PdfCache>(PdfCache{path, Open(path)});
            decoder.pdfCache = cache;
        }
        const auto pdfPage = cache->document.GetPage(page);
        const auto size = pdfPage.Size();
        const double display = std::min(double(maxWidth) / size.Width, double(maxHeight) / size.Height);
        const double scale = reduced ? display / 2 : display;

        winrt::Windows::Data::Pdf::PdfPageRenderOptions options;
        options.DestinationWidth(std::max(1u, static_cast<uint32_t>(size.Width * scale)));
        options.DestinationHeight(std::max(1u, static_cast<uint32_t>(size.Height * scale)));
        options.BitmapEncoderId(winrt::Windows::Graphics::Imaging::BitmapEncoder::BmpEncoderId());

        winrt::Windows::Storage::Streams::InMemoryRandomAccessStream stream;
        pdfPage.RenderToStreamAsync(stream, options).get();
        const auto length = static_cast<uint32_t>(stream.Size());
        winrt::Windows::Storage::Streams::Buffer buffer(length);
        stream.Seek(0);
        const auto filled = stream.ReadAsync(buffer, length, winrt::Windows::Storage::Streams::InputStreamOptions::None).get();
        Image image = decoder.Decode(filled.data(), filled.Length(), maxWidth, maxHeight);
        image.reduced = reduced;
        image.displayWidth = std::max(1u, static_cast<uint32_t>(size.Width * display));
        image.displayHeight = std::max(1u, static_cast<uint32_t>(size.Height * display));
        return image;
    });
}

} // namespace proto
