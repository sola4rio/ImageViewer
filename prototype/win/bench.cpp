// 試作B の計測: 展開(B2, B4)、読み込み(B5)、PDF(B6)
#include "loader.h"
#include "stats.h"

#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace proto;
using Clock = std::chrono::steady_clock;

namespace {

double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

// count 件を threads 本で処理し、1 件ごとの時間と全体の時間を返す。
struct Result { std::vector<double> each; double totalMs = 0; };

template <class F>
Result Run(unsigned threads, size_t count, F&& body)
{
    Result result;
    result.each.resize(count);
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    const auto start = Clock::now();
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            try {
                ComInit com;
                Decoder decoder;
                for (size_t i; !failed && (i = next++) < count;) {
                    const auto begin = Clock::now();
                    body(decoder, i);
                    result.each[i] = Ms(Clock::now() - begin);
                }
            } catch (const std::exception& e) {
                fprintf(stderr, "%s\n", e.what());
                failed = true;
            }
        });
    }
    for (auto& t : pool) t.join();
    if (failed) throw std::runtime_error("benchmark failed");
    result.totalMs = Ms(Clock::now() - start);
    return result;
}

void Print(const char* test, const char* detail, unsigned threads, const Result& r, double megabytes = 0)
{
    printf("%s,%s,%u,%zu,%.2f,%.2f,%.2f,%.1f,%.1f\n", test, detail, threads, r.each.size(), Percentile(r.each, 50),
           Percentile(r.each, 95), Percentile(r.each, 100), r.each.size() * 1000.0 / r.totalMs,
           megabytes * 1000.0 / r.totalMs);
}

void DecodeBench(const std::wstring& root, const char* label)
{
    const auto folders = EnumerateFolders(root);
    if (folders.empty()) throw std::runtime_error("no images");
    std::vector<Bytes> files;
    for (const auto& page : folders[0].pages) {
        if (page.pdfPage >= 0) continue;
        files.push_back(ReadWholeFile(page.path));
        if (files.size() == 100) break;
    }
    if (files.empty()) throw std::runtime_error("no images");
    const unsigned all = std::max(1u, std::thread::hardware_concurrency());
    struct Size { uint32_t w, h; const char* name; };
    for (const Size size : {Size{1920, 1080, "fhd"}, Size{3840, 2160, "4k"}}) {
        for (const auto mode : {DecodeMode::Transform, DecodeMode::Full}) {
            const std::string detail = std::string(label) + (mode == DecodeMode::Transform ? "-reduced-" : "-full-") + size.name;
            const auto body = [&](Decoder& d, size_t i) {
                const Bytes& f = files[i % files.size()];
                d.Decode(f.data.get(), f.size, size.w, size.h, mode);
            };
            Run(all, files.size(), body); // ウォームアップ
            Print("decode", detail.c_str(), 1, Run(1, files.size(), body));
            Print("decode", detail.c_str(), all, Run(all, files.size() * 3, body));
        }
    }
}

void ReadBench(const std::wstring& root)
{
    const auto folders = EnumerateFolders(root);
    if (folders.empty()) throw std::runtime_error("no images");
    const auto& pages = folders[0].pages;
    double megabytes = 0;
    for (const auto& page : pages) megabytes += page.fileBytes / 1e6;
    for (const unsigned threads : {1u, 2u, 4u, 8u}) {
        const auto r = Run(threads, pages.size(), [&](Decoder&, size_t i) { ReadWholeFile(pages[i].path, true); });
        Print("read", "uncached", threads, r, megabytes);
    }
}

void PdfBench(const std::wstring& path)
{
    const uint32_t count = PdfPageCount(path);
    if (count == 0) throw std::runtime_error("empty pdf");
    for (const unsigned threads : {1u, 4u}) {
        const size_t renders = std::max<size_t>(30, count);
        Print("pdf", "fhd", threads, Run(threads, renders, [&](Decoder& d, size_t i) {
            RenderPdfPage(d, path, static_cast<uint32_t>(i % count), 1920, 1080);
        }));
        Print("pdf", "4k", threads, Run(threads, renders, [&](Decoder& d, size_t i) {
            RenderPdfPage(d, path, static_cast<uint32_t>(i % count), 3840, 2160);
        }));
    }
}

// 展開だけを繰り返し、メモリが増え続けないかを調べる。
void LeakBench(const std::wstring& root)
{
    const auto folders = EnumerateFolders(root);
    if (folders.empty()) throw std::runtime_error("no images");
    const auto& pages = folders[0].pages;
    ComInit com;
    Decoder decoder;
    for (int round = 0; round <= 20; ++round) {
        if (round > 0) {
            for (int i = 0; i < 100; ++i) {
                const Bytes f = ReadWholeFile(pages[i % pages.size()].path);
                decoder.Decode(f.data.get(), f.size, 320, 240);
            }
        }
        PROCESS_MEMORY_COUNTERS_EX counters{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters);
        printf("leak,%d,%.2f\n", round * 100, counters.PrivateUsage / 1048576.0);
    }
}

// 上限ごとに、何枚を保持できるかを先読みの計画から数える(30 フォルダー、各 500 枚、1 枚 1MB)。
void PlanTable()
{
    printf("budget_mb,view,estimate,current_decoded,other_decoded,current_raw,neighbor_raw,far_raw\n");
    std::vector<FolderInfo> folders(30, FolderInfo{std::vector<uint64_t>(500, 1'000'000), 0});
    struct View { const char* name; uint64_t worst, average; };
    // average は、試験画像(横長と縦長が半分ずつ)を画面に収めた実際の大きさ
    const View views[] = {{"fhd", 1920ull * 1080 * 4, (1440ull + 764) * 1080 * 2}, {"4k", 3840ull * 2160 * 4, (2880ull + 1527) * 2160 * 2}};
    for (const uint64_t mb : {4096u, 2048u, 1024u, 512u, 256u}) {
        for (const View& view : views) {
            for (const bool worst : {true, false}) {
                size_t currentDecoded = 0, otherDecoded = 0, currentRaw = 0, neighborRaw = 0, farRaw = 0;
                for (const auto& item : BuildPlan(folders, {15, 250, 1}, worst ? view.worst : view.average, SplitBudget(mb << 20))) {
                    const bool current = item.folder == 15, neighbor = item.folder == 14 || item.folder == 16;
                    if (item.decode) ++(current ? currentDecoded : otherDecoded);
                    if (item.keepRaw) ++(current ? currentRaw : neighbor ? neighborRaw : farRaw);
                }
                printf("%llu,%s,%s,%zu,%zu,%zu,%zu,%zu\n", mb, view.name, worst ? "worst" : "average", currentDecoded, otherDecoded, currentRaw, neighborRaw, farRaw);
            }
        }
    }
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        if (argc < 3) {
            fwprintf(stderr, L"usage: proto_bench decode|decode-png|read|pdf|leak <path>\n");
            return 2;
        }
        ComInit com;
        const std::wstring command = argv[1];
        printf("test,detail,threads,count,median_ms,p95_ms,max_ms,per_second,mb_per_second\n");
        if (command == L"plan") PlanTable();
        else if (command == L"decode") DecodeBench(argv[2], "jpg");
        else if (command == L"decode-png") DecodeBench(argv[2], "png");
        else if (command == L"read") ReadBench(argv[2]);
        else if (command == L"leak") LeakBench(argv[2]);
        else if (command == L"pdf") PdfBench(argv[2]);
        else return 2;
        return 0;
    } catch (const std::exception& e) {
        fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
