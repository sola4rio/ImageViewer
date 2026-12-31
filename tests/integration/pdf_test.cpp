#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/page_loader.h"
#include "platform/pdf_document.h"
#include "platform/preloader.h"
#include "platform/win_error.h"
#include "sample_image.h"
#include "sample_pdf.h"
#include "temp_folder.h"
#include "test.h"
#include "wait_until.h"

#include <windows.h>

#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <optional>
#include <thread>

using namespace iv;
using namespace iv::test;
using namespace std::chrono_literals;

namespace {

constexpr uint64_t kPlenty = 1ull << 30;
constexpr Size kArea{300, 300};

FileBytes Bytes(const std::vector<uint8_t>& data) { return {data.begin(), data.end()}; }

std::shared_ptr<const PdfSource> InMemory(const std::vector<uint8_t>& data) { return std::make_shared<const PdfSource>(PdfFromBytes(Bytes(data))); }

template <class Function>
LoadError Reason(Function&& function)
{
    try {
        function();
        return LoadError::None;
    } catch (const LoadFailure& e) {
        return e.Reason();
    }
}

// 中央の色。BGR
uint32_t Center(const Image& image)
{
    const uint8_t* p = image.pixels.get() + size_t{image.size.height / 2} * image.Stride() + size_t{image.size.width / 2} * 4;
    return uint32_t{p[0]} << 16 | uint32_t{p[1]} << 8 | p[2];
}
constexpr uint32_t kRed = 0x0000FF, kBlue = 0xFF0000;

PageList PdfPages(uint32_t count, uint64_t bytes, bool direct)
{
    std::vector<PageInfo> pages;
    for (uint32_t page = 1; page <= count; ++page) pages.push_back({"a.pdf", bytes, false, 1, false, page, count, LoadError::None, direct});
    return std::make_shared<const std::vector<PageInfo>>(std::move(pages));
}

Plan PlanOf(std::initializer_list<size_t> pages, bool keepFile = true)
{
    Plan plan;
    for (const size_t page : pages) plan.items.push_back({0, page, true, keepFile, false});
    plan.hasCurrent = true;
    return plan;
}

const auto kIgnore = [] {};

} // namespace

TEST(PdfPageIsDrawnAtRequestedSize)
{
    const PdfDocument document(InMemory(MakePdf({3})));
    CHECK_EQ(document.PageCount(), 3u);
    CHECK(document.PageSize(1) == (Size{16384, 10923}) && document.PageSize(2) == (Size{10923, 16384}));
    for (const Size target : {Size{300, 200}, Size{1, 1}, Size{2999, 1999}}) {
        const Image image = document.Render(1, target);
        CHECK(image.size == target && image.sourceSize == document.PageSize(1) && Center(image) == kRed);
    }
    CHECK_EQ(Center(document.Render(2, {200, 300})), kBlue);
}

TEST(UnusablePdfHasReason)
{
    const std::vector<uint8_t> whole = MakePdf({3});
    const std::vector<std::pair<std::vector<uint8_t>, LoadError>> samples{
        {{}, LoadError::BadPdf}, {std::vector<uint8_t>(5000, 'x'), LoadError::BadPdf}, {{whole.begin(), whole.begin() + whole.size() / 2}, LoadError::BadPdf},
        {MakePdf({0}), LoadError::BadPdf}, {MakePdf({3, true}), LoadError::PasswordNeeded}};
    const TempFolder folder;
    for (const auto& [data, reason] : samples) {
        const std::wstring path = folder.Write(L"a.pdf", data);
        CHECK(Reason([&] { CountPdfPages(path, {}); }) == reason);
        CHECK(Reason([&] { const PdfDocument document(InMemory(data)); }) == reason);
    }
    CHECK(Reason([&] { CountPdfPages(folder.Path().wstring() + L"\\none.pdf", {}); }) == LoadError::NotFound);
}

TEST(PdfPagesAreCounted)
{
    const TempFolder folder;
    for (const PdfSample sample : {PdfSample{1}, PdfSample{1000}, PdfSample{40, false, 300000}}) // 最後のものは、読む場所が離れている
        CHECK_EQ(CountPdfPages(folder.Write(L"a.pdf", MakePdf(sample)), {}), static_cast<uint32_t>(sample.pages));
    // 不具合: 先読みを増やしながら調べたので、大きな PDF を「大きすぎる」とした
    CHECK_EQ(CountPdfPages(folder.Write(L"a.pdf", MakePdf({1000, false, 300000})), {}), 1000u);
    std::stop_source stop;
    stop.request_stop();
    CHECK(Reason([&] { CountPdfPages(folder.Path().wstring() + L"\\a.pdf", stop.get_token()); }) != LoadError::None);
}

// C++/WinRT が使い回す部品の生成元は、COM が終わると使えなくなる
TEST(PdfWorksAfterComIsReleased)
{
    const auto data = InMemory(MakePdf({1}));
    for (int i = 0; i < 5; ++i) {
        uint32_t color = 0;
        std::thread([&] {
            const ComScope com;
            color = Center(PdfDocument(data).Render(1, {60, 40}));
        }).join();
        CHECK_EQ(color, kRed);
    }
}

TEST(OpenPdfCanBeRenamedAndDeleted)
{
    const TempFolder folder;
    const std::wstring path = folder.Write(L"a.pdf", MakePdf({3})), renamed = folder.Path().wstring() + L"\\b.pdf";
    const PdfDocument document(std::make_shared<const PdfSource>(OpenPdfFile(path)));
    CHECK(MoveFileW(path.c_str(), renamed.c_str()));
    CHECK_EQ(Center(document.Render(2, {40, 60})), kBlue);
    CHECK(DeleteFileW(renamed.c_str()));
    CHECK_EQ(Center(document.Render(3, {60, 40})), kRed);
}

// Windows の部品はアプリと同じプロセスで動く。壊れた PDF を多数開いて、異常終了しないことを確かめる
TEST(DamagedPdfsDoNotCrash)
{
    const std::vector<uint8_t> whole = MakePdf({3});
    uint32_t random = 12345; // 固定シード
    int opened = 0, failed = 0;
    for (int i = 0; i < 400; ++i) {
        std::vector<uint8_t> data = whole;
        for (int k = 0; k <= i % 12; ++k) {
            random = random * 1103515245 + 12345;
            data[(random >> 8) % data.size()] = static_cast<uint8_t>(random >> 20);
        }
        const LoadError error = Reason([&] {
            const PdfDocument document(InMemory(data));
            for (uint32_t page = 1; page <= std::min(3u, document.PageCount()); ++page) document.Render(page, {60, 40});
        });
        ++(error == LoadError::None ? opened : failed);
    }
    CHECK(opened > 0 && failed > 0);
}

TEST(FolderListsPdfPages)
{
    const ComScope com;
    const TempFolder folder;
    folder.Write(L"1.jpg", MakeJpeg(30, 20));
    folder.Write(L"2.pdf", MakePdf({3}));
    folder.Write(L"3.pdf", std::vector<uint8_t>(100));
    folder.Write(L"4.pdf", MakePdf({2, true}));
    folder.Write(L"5.pdf", MakePdf({2}));
    folder.Write(L"6.jpg", MakeJpeg(30, 20));
    const UniqueHandle locked(CreateFileW((folder.Path().wstring() + L"\\5.pdf").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    CHECK(static_cast<bool>(locked));
    const std::vector<PageInfo> pages = ReadFolder(folder.Path().wstring(), {});
    std::vector<std::string> positions;
    for (const PageInfo& page : pages) positions.push_back(PagePosition(page));
    CHECK(positions == (std::vector<std::string>{"1.jpg", "2.pdf|1", "2.pdf|2", "2.pdf|3", "3.pdf|1", "4.pdf|1", "5.pdf|1", "6.jpg"}));
    if (pages.size() != 8) return;
    CHECK(pages[1].error == LoadError::None && pages[4].error == LoadError::BadPdf && pages[5].error == LoadError::PasswordNeeded && pages[6].error == LoadError::InUse);
}

TEST(PdfIsReadOnceAndShared)
{
    const std::vector<uint8_t> data = MakePdf({6, false, 100000});
    const auto reads = std::make_shared<std::atomic<int>>(0);
    Preloader::Functions f;
    f.readPdf = [=](const std::wstring&, const std::stop_token&, std::atomic<uint64_t>&) { return ++*reads, Bytes(data); };
    Preloader p(kIgnore, f);
    p.SetFolder(1, L"C:\\x", PdfPages(6, data.size(), false), 8);
    p.SetPlan(PlanOf({0, 1, 2, 3}), {1}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK_EQ(reads->load(), 1);
    CHECK_EQ(p.UsedBytes(), data.size() + 4 * 300 * 200 * 4);
    CHECK(p.Find({1, 0}) && Center(*p.Find({1, 0})) == kRed && p.Find({1, 1}) && Center(*p.Find({1, 1})) == kBlue);
    CHECK(p.FindPdf({1, 0}) && !p.FindFile({1, 0}));

    p.SetPlan(PlanOf({3, 4, 5}), {1}, kArea, kPlenty); // 後から加えたページも、同じ中身を使う
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.Find({1, 5}) && !p.Find({1, 0}));
    CHECK_EQ(reads->load(), 1);

    p.RemoveFolder(1);
    CHECK(WaitUntil([&] { return p.UsedBytes() == 0; })); // 開いていた文書も閉じる
}

// 枠が足りなくても、同じ PDF を読み直しながら進まない
TEST(PdfLargerThanLimitIsStillShown)
{
    const std::vector<uint8_t> data = MakePdf({3, false, 1 << 20});
    const auto reads = std::make_shared<std::atomic<int>>(0);
    Preloader::Functions f;
    f.readPdf = [=](const std::wstring&, const std::stop_token&, std::atomic<uint64_t>&) { return ++*reads, Bytes(data); };
    Preloader p(kIgnore, f);
    p.SetFolder(1, L"C:\\x", PdfPages(3, data.size(), false), 2);
    for (const size_t page : {0u, 1u, 2u}) {
        p.SetPlan(PlanOf({page}), {1}, kArea, 1 << 20);
        CHECK(WaitUntil([&] { return p.Find({1, page}) != nullptr; }));
    }
    CHECK_EQ(reads->load(), 1);
}

TEST(LocalPdfIsNotReadIntoMemory)
{
    const TempFolder folder;
    const std::vector<uint8_t> data = MakePdf({4, false, 100000});
    folder.Write(L"a.pdf", data);
    Preloader::Functions f;
    const auto reads = std::make_shared<std::atomic<int>>(0);
    f.readPdf = [=](const std::wstring&, const std::stop_token&, std::atomic<uint64_t>&) { return ++*reads, FileBytes(); };
    Preloader p(kIgnore, f);
    p.SetFolder(1, folder.Path().wstring(), PdfPages(4, data.size(), true), 2);
    p.SetPlan(PlanOf({0, 1, 2, 3}), {1}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.Find({1, 3}) && reads->load() == 0);
    CHECK_EQ(p.UsedBytes(), 4u * 300 * 200 * 4);
}

// 不具合: 描いたページのデータを Windows の部品が抱え続け、1,000ページの PDF で、先読み以外のメモリが 500MB を超えた
TEST(DrawnPagesDoNotPileUpInMemory)
{
    constexpr uint32_t kPages = 150;
    const TempFolder folder;
    folder.Write(L"a.pdf", MakePdf({kPages, false, 500000}));
    const auto memory = [] {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters);
        return counters.PrivateUsage;
    };
    Preloader p(kIgnore);
    p.SetFolder(1, folder.Path().wstring(), PdfPages(kPages, 1, true), 2);
    const size_t before = memory();
    size_t most = before;
    for (size_t page = 0; page < kPages; ++page) {
        p.SetPlan(PlanOf({page}), {1}, kArea, kPlenty);
        CHECK(WaitUntil([&] { return p.Find({1, page}) != nullptr; }));
        most = std::max(most, memory());
    }
#ifdef __SANITIZE_ADDRESS__
    (void)most; // 解放したメモリを検査のために残すので、量を確かめられない
#else
    CHECK(most - before < size_t{50} << 20); // 抱え続けると、150ページで約 85MB
#endif
}

// 不具合: 描いている途中でメモリが足りなくなると、Windows の部品がアプリごと異常終了することがあった。
// また、描けなかったページを「PDF を開けません」と扱い、メモリに余裕が戻っても描き直さなかった
TEST(PdfMemoryShortageIsNotDamage)
{
#ifndef __SANITIZE_ADDRESS__ // 検査の仕組みが、メモリ不足でプロセスを止める
    const std::shared_ptr<const PdfSource> file = InMemory(MakePdf({1}));
    const PdfDocument document(file);
    constexpr Size kSize{2000, 2000};
    CHECK(document.Render(1, kSize).size == kSize);

    const UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    CHECK(AssignProcessToJobObject(job.Get(), GetCurrentProcess()));
    const auto limit = [&job](size_t bytes) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        if (bytes) info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        info.ProcessMemoryLimit = bytes;
        return SetInformationJobObject(job.Get(), JobObjectExtendedLimitInformation, &info, sizeof info) != FALSE;
    };
    int shortages = 0, drawn = 0, others = 0;
    for (size_t spare = 2; spare <= 160; spare += 2) { // 足りなくなる場所を変える
        PROCESS_MEMORY_COUNTERS_EX counters{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters);
        CHECK(limit(counters.PrivateUsage + (spare << 20)));
        try {
            PdfDocument(file).Render(1, kSize);
            ++drawn;
        } catch (const std::bad_alloc&) {
            ++shortages;
        } catch (const LoadFailure&) {
            ++others;
        }
    }
    CHECK(limit(0));
    CHECK_EQ(others, 0);
    CHECK(shortages > 0 && drawn > 0);
    CHECK(document.Render(1, kSize).size == kSize); // 余裕が戻れば描ける
#endif
}

TEST(FailedPdfIsNotReadForEachPage){
    const std::vector<uint8_t> data = MakePdf({5});
    const auto reads = std::make_shared<std::atomic<int>>(0);
    const auto broken = std::make_shared<std::atomic<bool>>(true);
    Preloader::Functions f;
    f.readPdf = [=](const std::wstring&, const std::stop_token&, std::atomic<uint64_t>&) {
        ++*reads;
        if (*broken) throw LoadFailure(LoadError::InUse, "test");
        return Bytes(data);
    };
    Preloader p(kIgnore, f);
    p.SetFolder(1, L"C:\\x", PdfPages(5, data.size(), false), 4);
    p.SetPlan(PlanOf({0, 1, 2}), {1}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK_EQ(reads->load(), 1);
    CHECK(p.Error({1, 0}) == LoadError::InUse && p.Error({1, 2}) == LoadError::InUse);
    const auto events = p.TakeEvents();
    CHECK_EQ(std::ranges::count(events, Preloader::Event::Kind::Failed, &Preloader::Event::kind), 3);

    *broken = false;
    p.Retry({1, 1}); // 1ページを試し直せば、ほかのページも使えるようになる
    CHECK(WaitUntil([&] { return p.Find({1, 0}) && p.Find({1, 1}) && p.Find({1, 2}); }));
    CHECK_EQ(reads->load(), 2);
}

TEST(PdfReadShowsProgressAndCanBeCancelled)
{
    const std::vector<uint8_t> data = MakePdf({5});
    const auto reads = std::make_shared<std::atomic<int>>(0);
    const auto wait = std::make_shared<std::atomic<bool>>(true);
    Preloader::Functions f;
    f.readPdf = [=](const std::wstring&, const std::stop_token& stop, std::atomic<uint64_t>& done) {
        ++*reads;
        done = 100;
        WaitUntil([&] { return !*wait || stop.stop_requested(); });
        if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "test");
        return Bytes(data);
    };
    Preloader p(kIgnore, f);
    p.SetFolder(1, L"C:\\x", PdfPages(5, data.size(), false), 4);
    const Plan plan = PlanOf({0, 1, 2});
    p.SetPlan(plan, {1}, kArea, kPlenty);
    CHECK(WaitUntil([&] { const auto progress = p.ReadProgress({1, 2}); return progress && progress->done == 100 && progress->total == data.size(); }));

    p.Interrupt({1, 0});
    p.SetPlan(plan, {1}, kArea, kPlenty);
    CHECK(WaitUntil([&] { return p.Idle(); }));
    CHECK(p.Error({1, 0}) == LoadError::Cancelled && p.Error({1, 2}) == LoadError::Cancelled && !p.ReadProgress({1, 0}));
    CHECK_EQ(reads->load(), 1); // 次のページのために、すぐに読み直さない
    *wait = false;
    p.Retry({1, 0});
    CHECK(WaitUntil([&] { return p.Find({1, 0}) && p.Find({1, 2}); }));
}

TEST(ZoomedPdfPageIsDrawnAgain)
{
    const TempFolder folder;
    const std::wstring path = folder.Write(L"a.pdf", MakePdf({2}));
    for (const auto& pdf : {std::shared_ptr<const PdfSource>(), InMemory(MakePdf({2}))}) {
        std::atomic<bool> notified = false;
        PageLoader loader([&] { notified = true; });
        PageRequest request{7, path, {3000, 3000}};
        request.pdfPage = 2;
        request.pdf = pdf;
        loader.RequestPages({request});
        CHECK(WaitUntil([&] { return notified.load(); }));
        const auto pages = loader.TakePages();
        CHECK(pages.size() == 1 && pages[0].id == 7 && pages[0].error == LoadError::None && pages[0].image.size == (Size{2000, 3000}));
        if (!pages.empty() && pages[0].image.pixels) CHECK_EQ(Center(pages[0].image), kBlue);
    }
}
