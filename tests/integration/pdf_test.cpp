#include "core/utf8.h"
#include "platform/copy_store.h"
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
#include <fstream>
#include <future>
#include <iterator>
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

// 保存場所の代わりのフォルダー source にある a.pdf を、複製の対象として扱う
struct Copied {
    static constexpr uint32_t kPages = 4;
    TempFolder source, copies;
    std::vector<uint8_t> data = MakePdf({static_cast<int>(kPages), false, 1000000});
    PageList pages = PdfPages(kPages, data.size(), false);
    std::shared_ptr<std::atomic<int>> reads = std::make_shared<std::atomic<int>>(0); // メモリに読んだ回数
    CopyStore::Options options;

    Copied()
    {
        source.Write(L"a.pdf", data);
        options.folder = copies.Path().wstring();
        options.cleanupDelay = std::chrono::hours(1);
        options.roomTimeout = std::chrono::seconds(20); // 遅いPCでも、待つのをやめてメモリに読まないように
    }
    std::string Path() const { return ToUtf8(source.Path().wstring()); }
    Preloader::Functions Functions(const CopyStore& store) const
    {
        Preloader::Functions f;
        f.readPdf = [reads = reads](const std::wstring& path, const std::stop_token& stop, std::atomic<uint64_t>& done) { return ++*reads, ReadFileBytes(path, stop, done); };
        return store.Connect(f);
    }
    // すべてのページを表示できるまで待つ
    bool Show(Preloader& p) const
    {
        p.SetFolder(1, source.Path().wstring(), pages, 2);
        p.SetPlan(PlanOf({0, 1, 2, 3}), {1}, kArea, kPlenty);
        return WaitUntil([&] { return p.Idle(); }) && p.Find({1, 0}) && Center(*p.Find({1, 0})) == kRed && p.Find({1, 3}) && Center(*p.Find({1, 3})) == kBlue;
    }
    // 複製の画像と一時ファイル
    std::vector<std::filesystem::path> Files() const
    {
        std::vector<std::filesystem::path> files;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(copies.Path()))
            if (entry.is_regular_file() && entry.path().filename() != L"index.txt") files.push_back(entry.path());
        return files;
    }
    std::vector<uint8_t> Read(const std::filesystem::path& path) const
    {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }
};

bool Settled(const CopyStore& store) { return WaitUntil([&] { return store.Idle(); }); }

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

TEST(PdfIsCopiedWhileReading)
{
    Copied c;
    c.options.shrink = true; // PDF は縮小しない
    {
        CopyStore store(c.options, kIgnore);
        store.SetListing(c.Path(), c.pages, true);
        Preloader p(kIgnore, c.Functions(store));
        CHECK(c.Show(p));
        CHECK_EQ(p.UsedBytes(), 4u * 300 * 200 * 4); // 中身はメモリに置かない
        CHECK_EQ(c.reads->load(), 0);
        CHECK(Settled(store));
        CHECK(store.Count() == 1 && store.Bytes() == c.data.size() && c.Files().size() == 1 && c.Read(c.Files().front()) == c.data);
    }
    std::filesystem::remove(c.source.Path() / L"a.pdf"); // 切断中でも、複製から見られる
    CopyStore store(c.options, kIgnore);
    CHECK(Settled(store));
    c.pages = store.Listing(c.Path());
    CHECK(c.pages && c.pages->size() == Copied::kPages && (*c.pages)[3].pdfPage == 4);
    if (!c.pages) return;
    Preloader p(kIgnore, c.Functions(store));
    CHECK(c.Show(p));
    CHECK_EQ(p.UsedBytes(), 4u * 300 * 200 * 4);
    // 拡大のために開き直すときも、複製を使う
    const PageLoader::LoadPdfFunction fail = [](const std::wstring&, bool, const std::stop_token&) -> PdfSource { throw LoadFailure(LoadError::NotFound, "test"); };
    CHECK_EQ(store.Connect(fail)(c.source.Path().wstring() + L"\\a.pdf", false, {}).size, c.data.size());
}

TEST(PdfIsReadIntoMemoryWhenItCannotBeCopied)
{
    for (const int reason : {0, 1, 2}) {
        Copied c;
        if (reason == 0) c.options.enabled = false;
        if (reason == 1) c.options.capacity = c.data.size() - 1;
        if (reason == 2) c.options.freeSpace = [&c](const std::wstring&) { return std::optional<uint64_t>(c.options.lowSpace + c.data.size() - 1); }; // 書くと、空きの下限を割る
        CopyStore store(c.options, kIgnore);
        store.SetListing(c.Path(), c.pages, true);
        Preloader p(kIgnore, c.Functions(store));
        CHECK(c.Show(p));
        CHECK_EQ(c.reads->load(), 1);
        CHECK_EQ(p.UsedBytes(), c.data.size() + 4 * 300 * 200 * 4);
        CHECK(Settled(store));
        CHECK(store.Count() == 0 && c.Files().empty() && store.State() == CopyStore::Status::Ok);
    }
}

// 書いている途中で状況が変わっても、読んだ分は表示に使い、書きかけのファイルを残さない
TEST(PdfCopyIsDiscardedWhenNoLongerWanted)
{
    for (const int reason : {0, 1, 2}) {
        Copied c;
        const TempFolder other;
        CopyStore* target = nullptr;
        bool changed = false;
        c.options.copying = [&](uint64_t) {
            if (std::exchange(changed, true)) return;
            if (reason == 0) target->Clear();
            if (reason == 1) target->Configure({other.Path().wstring(), true, kPlenty, std::chrono::hours(24), false, {c.copies.Path().wstring()}});
            if (reason == 2) target->SetListing(c.Path(), PdfPages(2, 100, false), true); // 元のファイルが変わった
            WaitUntil([&] { return target->Idle(); });
        };
        CopyStore store(c.options, kIgnore);
        target = &store;
        store.SetListing(c.Path(), c.pages, true);
        CHECK(Settled(store));
        std::atomic<uint64_t> done = 0;
        std::optional<PdfSource> pdf = c.Functions(store).copyPdf(c.source.Path().wstring(), (*c.pages)[0], {}, done);
        CHECK(pdf && done == c.data.size());
        if (!pdf) continue;
        CHECK_EQ(PdfDocument(std::make_shared<const PdfSource>(std::move(*pdf))).PageCount(), Copied::kPages);
        CHECK(Settled(store));
        CHECK(store.Count() == 0 && WaitUntil([&] { return c.Files().empty(); }));
        if (reason == 0) CHECK(std::filesystem::is_empty(c.copies.Path())); // 記録とフォルダーも消えた
    }
}

// 書く場所の用意が遅ければ、待たずにメモリに読む。遅れて用意できた分は残さない
TEST(SlowCopyFolderDoesNotDelayPdf)
{
    Copied c;
    std::atomic<bool> stuck = true;
    c.options.roomTimeout = std::chrono::milliseconds(50);
    c.options.freeSpace = [&stuck](const std::wstring&) {
        WaitUntil([&] { return !stuck; });
        return std::optional<uint64_t>(100ull << 30);
    };
    CopyStore store(c.options, kIgnore);
    store.SetListing(c.Path(), c.pages, true);
    Preloader p(kIgnore, c.Functions(store));
    CHECK(c.Show(p));
    CHECK_EQ(c.reads->load(), 1);
    stuck = false;
    CHECK(Settled(store) && store.Count() == 0 && c.Files().empty());
    std::atomic<uint64_t> done = 0;
    CHECK(WaitUntil([&] { return c.Functions(store).copyPdf(c.source.Path().wstring(), (*c.pages)[0], {}, done).has_value(); })); // 次に読んだときに複製する
    CHECK(Settled(store) && store.Count() == 1);
}

TEST(InterruptedPdfCopyLeavesNothing)
{
    Copied c;
    std::stop_source stop;
    bool interrupted = false;
    c.options.copying = [&](uint64_t) { if (!std::exchange(interrupted, true)) stop.request_stop(); };
    CopyStore store(c.options, kIgnore);
    store.SetListing(c.Path(), c.pages, true);
    const auto copy = c.Functions(store).copyPdf;
    const std::wstring path = c.source.Path().wstring();
    std::atomic<uint64_t> done = 0;
    CHECK(Reason([&] { copy(path, (*c.pages)[0], stop.get_token(), done); }) == LoadError::ReadFailed);
    CHECK(Settled(store) && store.Count() == 0 && c.Files().empty());
    std::filesystem::rename(c.source.Path() / L"a.pdf", c.source.Path() / L"b.pdf");
    CHECK(Reason([&] { copy(path, (*c.pages)[0], {}, done); }) == LoadError::NotFound);
    CHECK(Settled(store) && c.Files().empty());
    std::filesystem::rename(c.source.Path() / L"b.pdf", c.source.Path() / L"a.pdf");
    CHECK(copy(path, (*c.pages)[0], {}, done).has_value()); // やり直せる
    CHECK(Settled(store) && store.Count() == 1 && c.Files().size() == 1);
}

TEST(DamagedPdfCopyIsReplaced)
{
    Copied c;
    CopyStore store(c.options, kIgnore);
    store.SetListing(c.Path(), c.pages, true);
    std::atomic<uint64_t> done = 0;
    CHECK(c.Functions(store).copyPdf(c.source.Path().wstring(), (*c.pages)[0], {}, done).has_value());
    CHECK(Settled(store) && c.Files().size() == 1);
    if (c.Files().size() != 1) return;
    std::ofstream(c.Files().front(), std::ios::binary) << std::string(c.data.size(), 'x');
    Preloader p(kIgnore, c.Functions(store));
    CHECK(c.Show(p));
    CHECK(Settled(store) && store.Count() == 1 && c.Files().size() == 1 && c.Read(c.Files().front()) == c.data);
}

TEST(UnchangedPdfIsNotOpenedAgain)
{
    const TempFolder folder;
    folder.Write(L"a.pdf", std::vector<uint8_t>(100)); // 開けば、壊れていると分かる
    folder.Write(L"b.pdf", MakePdf({2}));
    const std::wstring path = folder.Path().wstring();
    const std::vector<PageInfo> found = ReadFolder(path, {});
    CHECK_EQ(found.size(), 3u);
    std::vector<PageInfo> known;
    for (uint32_t page = 1; page <= 3; ++page) known.push_back({"a.pdf", 100, false, found[0].modified, false, page, 3});
    const auto count = [](const std::vector<PageInfo>& pages) { return std::ranges::count(pages, "a.pdf", &PageInfo::name); };
    CHECK_EQ(count(ReadFolderAgain(path, known, {})), 3);

    const TempFolder copies;
    CopyStore::Options options;
    options.folder = copies.Path().wstring();
    CopyStore store(options, kIgnore);
    store.SetListing(ToUtf8(path), std::make_shared<const std::vector<PageInfo>>(known), true);
    CHECK_EQ(count(store.FolderReader()(path, {})), 3);

    for (PageInfo& page : known) ++page.modified; // 変わっていれば、開いて確かめる
    const std::vector<PageInfo> again = ReadFolderAgain(path, known, {});
    CHECK(count(again) == 1 && again[0].error == LoadError::BadPdf);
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
