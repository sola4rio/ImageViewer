// テスト画像の生成。固定シードなので、何度実行しても同じ画素になる。
#include "decode.h"

#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {

struct Rng {
    uint64_t state;
    uint32_t Next()
    {
        state += 0x9E3779B97F4A7C15ull;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return static_cast<uint32_t>((z ^ (z >> 31)) >> 32);
    }
};

struct Shape { UINT width, height; };
constexpr Shape kPhoto{4000, 3000}; // 1200 万画素の写真を想定
constexpr Shape kScan{1654, 2339};  // A4 を 200dpi で読み取った紙面を想定

std::vector<uint8_t> MakePixels(Shape shape, uint64_t seed, double noise)
{
    Rng rng{seed};
    const double phase[3] = {rng.Next() % 628 / 100.0, rng.Next() % 628 / 100.0, rng.Next() % 628 / 100.0};
    const double fx = 2.0 + rng.Next() % 6, fy = 2.0 + rng.Next() % 6;
    std::vector<uint8_t> pixels(size_t{shape.width} * shape.height * 3);
    size_t i = 0;
    for (UINT y = 0; y < shape.height; ++y) {
        const double v = double(y) / shape.height * fy;
        for (UINT x = 0; x < shape.width; ++x) {
            const double u = double(x) / shape.width * fx;
            const uint32_t r = rng.Next();
            const double grain = ((r & 0xffff) / 65535.0 - 0.5) * noise;
            const double base = std::sin(u * 3.1 + phase[0]) * std::cos(v * 2.7 + phase[1]);
            for (int c = 0; c < 3; ++c) {
                const double value = 128 + 80 * base + 30 * std::sin(u + v + phase[2] + c * 1.7) + grain;
                pixels[i++] = static_cast<uint8_t>(std::clamp(value, 0.0, 255.0));
            }
        }
    }
    return pixels;
}

std::vector<uint8_t> Encode(IWICImagingFactory* factory, Shape shape, std::vector<uint8_t>& pixels, bool png)
{
    using proto::Check;
    ComPtr<IStream> stream;
    Check(CreateStreamOnHGlobal(nullptr, TRUE, &stream), "CreateStreamOnHGlobal");
    ComPtr<IWICBitmapEncoder> encoder;
    Check(factory->CreateEncoder(png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg, nullptr, &encoder), "CreateEncoder");
    Check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Initialize");
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    Check(encoder->CreateNewFrame(&frame, &options), "CreateNewFrame");
    if (!png) {
        PROPBAG2 name{};
        wchar_t quality[] = L"ImageQuality";
        name.pstrName = quality;
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_R4;
        value.fltVal = 0.85f;
        Check(options->Write(1, &name, &value), "IPropertyBag2::Write");
    }
    Check(frame->Initialize(options.Get()), "Initialize(frame)");
    Check(frame->SetSize(shape.width, shape.height), "SetSize");
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    Check(frame->SetPixelFormat(&format), "SetPixelFormat");
    if (format != GUID_WICPixelFormat24bppBGR) throw proto::HrError(E_UNEXPECTED, "SetPixelFormat");
    Check(frame->WritePixels(shape.height, shape.width * 3, static_cast<UINT>(pixels.size()), pixels.data()), "WritePixels");
    Check(frame->Commit(), "Commit(frame)");
    Check(encoder->Commit(), "Commit");

    STATSTG stat{};
    Check(stream->Stat(&stat, STATFLAG_NONAME), "Stat");
    std::vector<uint8_t> result(static_cast<size_t>(stat.cbSize.QuadPart));
    Check(stream->Seek({}, STREAM_SEEK_SET, nullptr), "Seek");
    ULONG got = 0;
    Check(stream->Read(result.data(), static_cast<ULONG>(result.size()), &got), "Read");
    if (got != result.size()) throw proto::HrError(E_UNEXPECTED, "Read");
    return result;
}

// 1MB 前後になるノイズ量を二分探索で決める。
double Calibrate(IWICImagingFactory* factory, Shape shape)
{
    double low = 0, high = 200;
    for (int i = 0; i < 10; ++i) {
        const double mid = (low + high) / 2;
        auto pixels = MakePixels(shape, 1, mid);
        (Encode(factory, shape, pixels, false).size() < 1'000'000 ? low : high) = mid;
    }
    return low;
}

void Save(const fs::path& path, const std::vector<uint8_t>& data)
{
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!out.flush()) throw std::runtime_error("write failed");
}

// JPEG を 1 ページに 1 枚貼った PDF(紙面を読み取った PDF と同じ構造)。
std::vector<uint8_t> MakePdf(const std::vector<std::vector<uint8_t>>& jpegs, Shape shape)
{
    std::vector<uint8_t> out;
    std::vector<size_t> offsets;
    const auto text = [&](const std::string& s) { out.insert(out.end(), s.begin(), s.end()); };
    const auto begin = [&] { offsets.push_back(out.size()); text(std::to_string(offsets.size()) + " 0 obj\n"); };

    text("%PDF-1.4\n");
    begin();
    text("<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    begin();
    text("<< /Type /Pages /Count " + std::to_string(jpegs.size()) + " /Kids [");
    for (size_t i = 0; i < jpegs.size(); ++i) text(std::to_string(3 + i * 3) + " 0 R ");
    text("] >>\nendobj\n");
    for (size_t i = 0; i < jpegs.size(); ++i) {
        const std::string content = "q 595 0 0 842 0 0 cm /I Do Q";
        begin();
        text("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents " + std::to_string(4 + i * 3) +
             " 0 R /Resources << /XObject << /I " + std::to_string(5 + i * 3) + " 0 R >> >> >>\nendobj\n");
        begin();
        text("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "\nendstream\nendobj\n");
        begin();
        text("<< /Type /XObject /Subtype /Image /Width " + std::to_string(shape.width) + " /Height " +
             std::to_string(shape.height) + " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode /Length " +
             std::to_string(jpegs[i].size()) + " >>\nstream\n");
        out.insert(out.end(), jpegs[i].begin(), jpegs[i].end());
        text("\nendstream\nendobj\n");
    }
    const size_t xref = out.size();
    text("xref\n0 " + std::to_string(offsets.size() + 1) + "\n0000000000 65535 f \n");
    for (const size_t offset : offsets) {
        char line[32];
        sprintf_s(line, "%010zu 00000 n \n", offset);
        text(line);
    }
    text("trailer\n<< /Size " + std::to_string(offsets.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
         std::to_string(xref) + "\n%%EOF\n");
    return out;
}

template <class F>
void Parallel(int count, F&& body)
{
    std::atomic<int> next{0};
    std::atomic<bool> failed{false};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency() / 2); ++t) {
        threads.emplace_back([&] {
            try {
                proto::ComInit com;
                proto::Decoder decoder;
                for (int i; !failed && (i = next++) < count;) body(decoder.Factory(), i);
            } catch (const std::exception& e) {
                fprintf(stderr, "%s\n", e.what());
                failed = true;
            }
        });
    }
    for (auto& t : threads) t.join();
    if (failed) throw std::runtime_error("generation failed");
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc < 4) {
            fwprintf(stderr, L"usage: proto_gen <out> <folders> <images per folder>\n");
            return 2;
        }
        const fs::path out = argv[1];
        const int folders = _wtoi(argv[2]);
        const int images = _wtoi(argv[3]);
        if (folders < 1 || images < 1) return 2;
        if (fs::exists(out) && !fs::is_empty(out)) {
            fwprintf(stderr, L"output folder is not empty\n");
            return 2;
        }

        proto::ComInit com;
        proto::Decoder decoder;
        const double photoNoise = Calibrate(decoder.Factory(), kPhoto);
        const double scanNoise = Calibrate(decoder.Factory(), kScan);

        const fs::path jpg = out / L"jpg";
        const fs::path first = jpg / L"folder1";
        fs::create_directories(first);
        const auto fileName = [](int i, const wchar_t* ext) { return std::to_wstring(i + 1) + ext; }; // 自然順の確認を兼ね、0 埋めしない
        Parallel(images, [&](IWICImagingFactory* factory, int i) {
            const bool photo = i % 2 == 0;
            const Shape shape = photo ? kPhoto : kScan;
            auto pixels = MakePixels(shape, 1000 + i, photo ? photoNoise : scanNoise);
            Save(first / fileName(i, L".jpg"), Encode(factory, shape, pixels, false));
        });
        // 2 件目以降はハードリンクにして、ディスクを節約する。
        for (int f = 1; f < folders; ++f) {
            const fs::path dir = jpg / (L"folder" + std::to_wstring(f + 1));
            fs::create_directories(dir);
            for (int i = 0; i < images; ++i) fs::create_hard_link(first / fileName(i, L".jpg"), dir / fileName(i, L".jpg"));
        }

        const fs::path png = out / L"png";
        fs::create_directories(png);
        Parallel(20, [&](IWICImagingFactory* factory, int i) {
            auto pixels = MakePixels(kScan, 5000 + i, 4);
            Save(png / fileName(i, L".png"), Encode(factory, kScan, pixels, true));
        });

        std::vector<std::vector<uint8_t>> pages(30);
        Parallel(static_cast<int>(pages.size()), [&](IWICImagingFactory* factory, int i) {
            auto pixels = MakePixels(kScan, 9000 + i, scanNoise);
            pages[i] = Encode(factory, kScan, pixels, false);
        });
        const fs::path pdf = out / L"pdf";
        fs::create_directories(pdf);
        Save(pdf / L"scan.pdf", MakePdf(pages, kScan));
        printf("photo noise %.1f, scan noise %.1f\n", photoNoise, scanNoise);
        return 0;
    } catch (const std::exception& e) {
        fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
