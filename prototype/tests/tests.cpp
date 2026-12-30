#include "loader.h"
#include "plan.h"
#include "stats.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace proto;

namespace {

int failures = 0;

void Expect(bool ok, const char* expression, int line)
{
    if (ok) return;
    ++failures;
    fprintf(stderr, "line %d: %s\n", line, expression);
}
#define EXPECT(e) Expect((e), #e, __LINE__)

std::vector<FolderInfo> MakeFolders(size_t folders, size_t pages, uint64_t bytes = 1)
{
    return std::vector<FolderInfo>(folders, FolderInfo{std::vector<uint64_t>(pages, bytes), 0});
}

bool Is(const PlanItem& item, uint32_t folder, uint32_t page) { return item.folder == folder && item.page == page; }

size_t CountDecoded(const std::vector<PlanItem>& plan)
{
    size_t n = 0;
    for (const auto& item : plan) n += item.decode;
    return n;
}

void TestPercentile()
{
    EXPECT(Percentile({}, 95) == 0);
    EXPECT(Percentile({7}, 95) == 7);
    std::vector<double> v;
    for (int i = 100; i >= 1; --i) v.push_back(i);
    EXPECT(Percentile(v, 50) == 50);
    EXPECT(Percentile(v, 95) == 95);
    EXPECT(Percentile(v, 100) == 100);
}

void TestPriorityOrder()
{
    auto folders = MakeFolders(4, 10);
    folders[2].representative = 7;
    const auto plan = BuildPlan(folders, {1, 5, 1}, 1, {1000, 1000, 1000});
    EXPECT(plan.size() > 8);
    EXPECT(Is(plan[0], 1, 5)); // 表示中
    EXPECT(Is(plan[1], 1, 6)); // 前後 2 枚は進行方向が先
    EXPECT(Is(plan[2], 1, 4));
    EXPECT(Is(plan[3], 1, 7));
    EXPECT(Is(plan[4], 1, 3));
    EXPECT(Is(plan[5], 2, 7)); // 隣接フォルダーの代表画像
    EXPECT(Is(plan[6], 0, 0));
    EXPECT(Is(plan[7], 3, 0)); // 残りの代表画像
    EXPECT(Is(plan[8], 1, 8)); // 表示中のフォルダーの残り

    const auto back = BuildPlan(folders, {1, 5, -1}, 1, {1000, 1000, 1000});
    EXPECT(Is(back[1], 1, 4));
}

void TestBudgets()
{
    const auto folders = MakeFolders(10, 100, 10);
    // 代表画像 3 件分、表示中 20 件分、元ファイル 50 件分
    const auto plan = BuildPlan(folders, {0, 0, 1}, 100, {300, 2000, 500});
    EXPECT(CountDecoded(plan) == 23);
    uint64_t raw = 0;
    for (const auto& item : plan) raw += item.keepRaw ? 10 : 0;
    EXPECT(raw == 500);

    // 代表画像の余りは表示中のフォルダーに回る
    const auto single = BuildPlan(MakeFolders(1, 100, 10), {0, 0, 1}, 100, {300, 2000, 500});
    EXPECT(CountDecoded(single) == 23);
}

// 上限が小さく、代表画像の余りが後から回ってくる場合も、展開する対象は表示中のページに近い順であること。
void TestSmallBudgetKeepsNearestPages()
{
    const auto folders = MakeFolders(1, 100);
    for (uint64_t slots = 2; slots <= 4; ++slots) { // 1 は画質を下げる条件(TestReducedQuality)
        const auto plan = BuildPlan(folders, {0, 50, 1}, 100, {slots * 100, slots * 100, 1000});
        const auto next = BuildPlan(folders, {0, 51, 1}, 100, {slots * 100, slots * 100, 1000});
        uint32_t farthest = 0;
        size_t added = 0;
        for (const auto& item : plan)
            if (item.decode) farthest = std::max(farthest, item.page > 50 ? item.page - 50 : 50 - item.page);
        for (const auto& item : next) {
            if (!item.decode) continue;
            const bool had = std::any_of(plan.begin(), plan.end(), [&](const PlanItem& p) { return p.decode && p.page == item.page; });
            added += !had;
        }
        EXPECT(CountDecoded(plan) == slots * 2);
        EXPECT(farthest == slots); // 抜けがなければ、2n 枚の最も遠いページは n 枚先
        EXPECT(added == 1);        // 1 枚めくるごとに、新しく展開するのは 1 枚
    }
}

const PlanItem* Get(const std::vector<PlanItem>& plan, uint32_t folder, uint32_t page)
{
    for (const auto& item : plan)
        if (Is(item, folder, page)) return &item;
    return nullptr;
}

bool Decoded(const std::vector<PlanItem>& plan, uint32_t folder, uint32_t page)
{
    const PlanItem* item = Get(plan, folder, page);
    return item && item->decode;
}

// 枠が少ないときは、進む方向の 2 枚先までを、戻る方向と代表画像より優先すること。
void TestScarceBudgetPrefersForward()
{
    const auto folders = MakeFolders(5, 100);
    const auto forward = BuildPlan(folders, {2, 50, 1}, 100, {150, 150, 1000}); // 計 3 枚分
    EXPECT(CountDecoded(forward) == 3);
    EXPECT(Decoded(forward, 2, 50) && Decoded(forward, 2, 51) && Decoded(forward, 2, 52));
    const auto backward = BuildPlan(folders, {2, 50, -1}, 100, {150, 150, 1000});
    EXPECT(Decoded(backward, 2, 49) && Decoded(backward, 2, 48));
    const auto six = BuildPlan(folders, {2, 50, 1}, 100, {300, 300, 1000}); // 計 6 枚分
    EXPECT(Decoded(six, 2, 52) && Decoded(six, 2, 49) && Decoded(six, 3, 0) && Decoded(six, 1, 0));
    for (const auto& item : six) EXPECT(!item.reduced);
}

// 2 枚先まで入らなければ画質を下げ、止まったら表示中だけを本来の大きさに戻すこと。
void TestReducedQuality()
{
    const auto folders = MakeFolders(1, 100);
    const auto moving = BuildPlan(folders, {0, 50, 1}, 100, {100, 100, 1000}); // 2 枚分 = 半分の大きさなら 8 枚分
    EXPECT(CountDecoded(moving) == 8);
    for (const auto& item : moving) EXPECT(!item.decode || item.reduced);
    EXPECT(Decoded(moving, 0, 51) && Decoded(moving, 0, 52));

    const auto settled = BuildPlan(folders, {0, 50, 1, true}, 100, {100, 100, 1000});
    EXPECT(!settled[0].reduced && settled[0].decode);
    EXPECT(CountDecoded(settled) == 5); // 本来の大きさ 1 枚 + 半分の大きさ 4 枚
    EXPECT(Get(settled, 0, 51) && Get(settled, 0, 51)->reduced);
}

// 実際の大きさが分かっているページは、その値で数えること。
void TestKnownSizes()
{
    auto folders = MakeFolders(1, 100);
    EXPECT(CountDecoded(BuildPlan(folders, {0, 50, 1}, 100, {500, 500, 1000})) == 10);
    folders[0].decodedBytes.assign(100, 50);
    EXPECT(CountDecoded(BuildPlan(folders, {0, 50, 1}, 100, {500, 500, 1000})) == 20);
    folders[0].decodedBytes.assign(100, 0);
    EXPECT(CountDecoded(BuildPlan(folders, {0, 50, 1}, 100, {500, 500, 1000})) == 10);
}

void TestEdges()
{
    EXPECT(BuildPlan({}, {0, 0, 1}, 1, {1, 1, 1}).empty());
    EXPECT(BuildPlan(MakeFolders(1, 0), {0, 0, 1}, 1, {1, 1, 1}).empty());

    // 上限が 0 でも、表示中のページは展開する
    const auto plan = BuildPlan(MakeFolders(3, 5), {1, 4, 1}, 100, {0, 0, 0});
    EXPECT(plan.size() == 1 && Is(plan[0], 1, 4) && plan[0].decode && !plan[0].keepRaw);

    // 代表画像の番号が範囲外なら先頭を使う
    auto folders = MakeFolders(2, 3);
    folders[1].representative = 99;
    const auto fixed = BuildPlan(folders, {0, 0, 1}, 1, {10, 10, 10});
    EXPECT(Is(fixed[3], 1, 0));

    // 重複なし
    const auto all = BuildPlan(MakeFolders(3, 50), {1, 20, 1}, 1, {1000, 1000, 1000});
    EXPECT(all.size() == 150);
}

void TestBrokenImage()
{
    ComInit com;
    Decoder decoder;
    const uint8_t junk[64] = {0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3};
    bool threw = false;
    try {
        decoder.Decode(junk, sizeof junk, 100, 100);
    } catch (const HrError&) {
        threw = true;
    }
    EXPECT(threw);

    threw = false;
    try {
        ReadWholeFile(L"Z:\\no-such-folder\\no-such-file.jpg");
    } catch (const HrError&) {
        threw = true;
    }
    EXPECT(threw);
}

// 文書を保持したままスレッドと COM を終了しても、プロセスが落ちないこと。
void TestPdfOnWorkerThread()
{
    const std::string objects[] = {
        "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n",
        "2 0 obj\n<< /Type /Pages /Count 1 /Kids [3 0 R] >>\nendobj\n",
        "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 200] >>\nendobj\n",
    };
    std::string pdf = "%PDF-1.4\n", xref = "xref\n0 4\n0000000000 65535 f \n";
    for (const auto& object : objects) {
        char line[32];
        sprintf_s(line, "%010zu 00000 n \n", pdf.size());
        xref += line;
        pdf += object;
    }
    const size_t start = pdf.size();
    pdf += xref + "trailer\n<< /Size 4 /Root 1 0 R >>\nstartxref\n" + std::to_string(start) + "\n%%EOF\n";

    const auto path = std::filesystem::temp_directory_path() /
                      ("iv-proto-" + std::to_string(GetCurrentProcessId()) + ".pdf");
    std::ofstream(path, std::ios::binary) << pdf;
    bool rendered = false;
    std::thread([&] {
        try {
            ComInit com;
            Decoder decoder;
            const Image image = RenderPdfPage(decoder, path.wstring(), 0, 400, 400);
            rendered = image.width == 200 && image.height == 400;
        } catch (const std::exception& e) {
            fprintf(stderr, "%s\n", e.what());
        }
    }).join();
    EXPECT(rendered);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

// 上限に収まらず、展開も元ファイルの保持もしない PDF ページが計画にあっても、落ちずに完了すること。
void TestPdfPageOutsideDecodeBudget()
{
    Folder folder{L"pdf", {{L"unused.pdf", 0, 0}, {L"unused.pdf", 0, 1}}};
    Loader loader({folder}, 4, {[](uint64_t) {}, [] {}, [](uint64_t) {}});
    loader.SetPlan({{0, 0, false, true}, {0, 1, false, true}}, 100, 100);
    EXPECT(loader.WaitIdle(std::chrono::seconds(10)));
    EXPECT(loader.Stats().failures == 0);
}

// 読めないファイルは失敗として記録し、他のページの処理は続けること。
void TestLoaderFailure()
{
    Folder folder{L"x", {{L"Z:\\no-such-folder\\1.jpg", 1, -1}, {L"Z:\\no-such-folder\\2.jpg", 1, -1}}};
    Loader loader({folder}, 2, {[](uint64_t) {}, [] {}, [](uint64_t) {}});
    loader.SetPlan({{0, 0, true, true}, {0, 1, true, true}}, 100, 100);
    EXPECT(loader.WaitIdle(std::chrono::seconds(30)));
    EXPECT(loader.Failed(MakeKey(0, 0)) && loader.Failed(MakeKey(0, 1)));
    EXPECT(loader.Stats().failures == 2);
}

// 画質を下げた画像を本来の大きさに差し替えたとき、古い画像が解放され、待ちが終わること。
void TestLoaderReplacesReducedImage()
{
    constexpr uint32_t side = 64, pixelBytes = side * side * 4;
    BITMAPFILEHEADER file{0x4D42, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + pixelBytes, 0, 0,
                          sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    BITMAPINFOHEADER info{sizeof(BITMAPINFOHEADER), side, side, 1, 32, BI_RGB, pixelBytes, 0, 0, 0, 0};
    const auto path = std::filesystem::temp_directory_path() / ("iv-proto-" + std::to_string(GetCurrentProcessId()) + ".bmp");
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(&file), sizeof file);
        out.write(reinterpret_cast<const char*>(&info), sizeof info);
        out << std::string(pixelBytes, '\x40');
    }
    {
        Loader loader({Folder{L"x", {{path.wstring(), 1, -1}}}}, 2, {[](uint64_t) {}, [] {}, [](uint64_t) {}});
        PlanItem item{0, 0, true, true, true};
        loader.SetPlan({item}, 100, 100);
        loader.WaitIdle(std::chrono::seconds(2)); // 大きさを受け取るまでは終わらない
        const auto measured = loader.TakeMeasured();
        EXPECT(measured.size() == 1 && measured[0].size.width == side && measured[0].size.height == side);
        EXPECT(loader.WaitIdle(std::chrono::seconds(5)));
        auto image = loader.Find(MakeKey(0, 0));
        EXPECT(image && image->reduced && image->width == side / 2 && image->displayWidth == side);
        image.reset();

        item.reduced = false;
        loader.SetPlan({item}, 100, 100);
        EXPECT(loader.WaitIdle(std::chrono::seconds(5)));
        image = loader.Find(MakeKey(0, 0));
        EXPECT(image && !image->reduced && image->width == side);
        EXPECT(loader.Stats().decodedBytes == pixelBytes);
    }
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

} // namespace

int main()
{
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT); // 異常終了時にダイアログで止まらない
    TestLoaderFailure();
    TestLoaderReplacesReducedImage();
    TestPdfPageOutsideDecodeBudget();
    TestPdfOnWorkerThread();
    TestPercentile();
    TestPriorityOrder();
    TestBudgets();
    TestSmallBudgetKeepsNearestPages();
    TestScarceBudgetPrefersForward();
    TestReducedQuality();
    TestKnownSizes();
    TestEdges();
    TestBrokenImage();
    printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
