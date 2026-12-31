#include "core/copy_index.h"
#include "core/copy_plan.h"
#include "test.h"

using namespace iv;

namespace {

constexpr uint64_t kDay = 86400, kNow = 100 * kDay, kKeep = 14 * kDay, kGb = 1ull << 30;

CopyIndex Sample()
{
    return {"\\\\server\\写真", 1000, {{"1.jpg", 10, false, 5}, {"タブ\t付き.png", 20, true, 6}},
            {{1, "1.jpg", 10, 5, 10, {}}, {7, "タブ\t付き.png", 20, 6, 8, {4000, 3000}}}};
}

} // namespace

TEST(CopyIndexRoundTrips)
{
    const CopyIndex index = Sample();
    const ParsedIndex parsed = ParseIndex(FormatIndex(index));
    CHECK(parsed.status == StateStatus::Ok && !parsed.torn);
    CHECK(parsed.index.path == index.path && parsed.index.accessed == 1000 && parsed.index.copies == index.copies);
    CHECK(parsed.index.pages.size() == 2 && parsed.index.pages[1].name == "タブ\t付き.png" && parsed.index.pages[1].bytes == 20 &&
          parsed.index.pages[1].notDownloaded && parsed.index.pages[1].modified == 6);
}

TEST(CopyIndexKeepsLinesBeforeInterruption)
{
    // 書き足している途中で強制終了した。どこで途切れても、それより前の複製は使える
    const std::string whole = FormatIndex(Sample()), added = FormatCopy({8, "3.jpg", 1, 2, 3, {}});
    for (size_t length = 1; length < added.size(); ++length) {
        const ParsedIndex parsed = ParseIndex(whole + added.substr(0, length));
        CHECK(parsed.status == StateStatus::Ok && parsed.torn && parsed.index.copies.size() == 2);
    }
    const ParsedIndex later = ParseIndex(whole + added + FormatAccess(2000));
    CHECK(later.index.copies.size() == 3 && later.index.accessed == 2000 && !later.torn);
}

TEST(CopyIndexRejectsDamage)
{
    const std::string whole = FormatIndex(Sample());
    CHECK(ParseIndex("").status == StateStatus::Damaged);
    CHECK(ParseIndex(whole.substr(0, whole.find("pages\t"))).status == StateStatus::Damaged);
    CHECK(ParseIndex(whole + "??\n").status == StateStatus::Damaged);
    CHECK(ParseIndex(whole + "copy\t-1\tx\t1\t1\t1\t0\t0\n").status == StateStatus::Damaged);
    CHECK(ParseIndex(whole + "copy\t..\\x\tx\t1\t1\t1\t0\t0\n").status == StateStatus::Damaged); // 複製先の外を指せない
    std::string newer = whole;
    newer.replace(newer.find(" 1\n"), 3, " 2\n");
    CHECK(ParseIndex(newer).status == StateStatus::Newer);
}

TEST(CleanupRemovesExpiredThenOldest)
{
    const std::vector<CopyUsage> folders{{kNow - 1, 40}, {kNow - kKeep - 1, 30}, {kNow - kKeep, 20}, {kNow - 5, 10}};
    CHECK(PlanCleanup(folders, kNow, kKeep, 1000, 0) == (std::vector<CleanupStep>{{1}})); // ちょうど期限の日は残す
    CHECK(PlanCleanup(folders, kNow, kKeep, 70, 0) == (std::vector<CleanupStep>{{1}}));
    CHECK(PlanCleanup(folders, kNow, kKeep, 69, 0) == (std::vector<CleanupStep>{{1}, {2, 1}}));
    CHECK(PlanCleanup(folders, kNow, kKeep, 45, 0) == (std::vector<CleanupStep>{{1}, {2, 20}, {3, 5}}));
    CHECK(PlanCleanup({{kNow + 50, 10}}, kNow, kKeep, 10, 0).empty()); // 時計が戻された
    CHECK(PlanCleanup({}, kNow, kKeep, 0, 0).empty());
}

TEST(RoomIsMadeOnlyFromOlderFolders)
{
    const std::vector<CopyUsage> folders{{3, 40}, {1, 30}, {2, 20}, {4, 10}};
    CHECK(PlanRoom(folders, 0, 10, 110)->empty());
    CHECK(*PlanRoom(folders, 0, 10, 100) == (std::vector<CleanupStep>{{1, 10}}));
    CHECK(*PlanRoom(folders, 0, 10, 65) == (std::vector<CleanupStep>{{1, 30}, {2, 15}}));
    CHECK(!PlanRoom(folders, 0, 10, 55)); // 新しく見たフォルダーは消さず、複製をあきらめる
    CHECK(!PlanRoom(folders, 1, 1, 100));
    CHECK(!PlanRoom(folders, 0, 200, 100));
}

TEST(LowRatedCopiesAreRemovedFirst)
{
    // 見た日時は新しいが、評価のないものと低いものから消す。同じ評価なら古い順
    const std::vector<CopyUsage> folders{{kNow - 9, 10, 5}, {kNow - 1, 10, 0}, {kNow - 2, 10, 1}, {kNow - 3, 10, 1}, {kNow - 8, 10, 3}};
    CHECK(PlanCleanup(folders, kNow, kKeep, 40, 4) == (std::vector<CleanupStep>{{1, 10}}));
    CHECK(PlanCleanup(folders, kNow, kKeep, 30, 4) == (std::vector<CleanupStep>{{1, 10}, {3, 10}}));
    CHECK(PlanCleanup(folders, kNow, kKeep, 10, 4) == (std::vector<CleanupStep>{{1, 10}, {3, 10}, {2, 10}, {4, 10}}));
    CHECK(PlanCleanup(folders, kNow, kKeep, 0, 4).size() == 5); // 上限は、評価が高くても守る
    const std::vector<CopyUsage> viewing{{kNow, 10, 0, true}, {kNow - 1, 10, 5}};
    CHECK(PlanCleanup(viewing, kNow, kKeep, 10, 4) == (std::vector<CleanupStep>{{1, 10}})); // 開いているものは最後
}

TEST(HighRatedCopiesOutliveRetention)
{
    const uint64_t old = kNow - kKeep - 1;
    const std::vector<CopyUsage> folders{{old, 10, 4}, {old, 10, 3}, {old, 10, 5}, {old, 10, 0}, {kNow, 10, 0}};
    CHECK(PlanCleanup(folders, kNow, kKeep, 100, 4) == (std::vector<CleanupStep>{{3}, {1}}));
    CHECK(PlanCleanup(folders, kNow, kKeep, 100, 5) == (std::vector<CleanupStep>{{3}, {1}, {0}}));
    CHECK(PlanCleanup(folders, kNow, kKeep, 100, 1) == (std::vector<CleanupStep>{{3}}));
    CHECK_EQ(PlanCleanup(folders, kNow, kKeep, 100, 0).size(), 4u); // 残さない設定
    CHECK(PlanCleanup(folders, kNow, kKeep, 20, 4) == (std::vector<CleanupStep>{{3}, {1}, {4, 10}})); // 期限内の低いものを、期限を過ぎた高いものより先に消す
}

TEST(RoomIsMadeFromLowerRatedFolders)
{
    const std::vector<CopyUsage> folders{{5, 10, 3}, {9, 10, 0}, {8, 10, 2}, {4, 10, 3}, {6, 10, 3}, {1, 10, 4}};
    CHECK(*PlanRoom(folders, 0, 10, 60) == (std::vector<CleanupStep>{{1, 10}})); // 後に見たものでも、評価が低ければ消す
    CHECK(*PlanRoom(folders, 0, 30, 60) == (std::vector<CleanupStep>{{1, 10}, {2, 10}, {3, 10}}));
    CHECK(!PlanRoom(folders, 0, 31, 60)); // 同じ評価で後に見たものと、評価の高いものは消さない
    const std::vector<CopyUsage> viewing{{5, 10, 3}, {9, 10, 0, true}};
    CHECK(!PlanRoom(viewing, 0, 10, 20)); // 開いているフォルダーは消さない
}

TEST(CopyingStopsAndResumesByFreeSpace)
{
    DiskSpaceGate gate(5 * kGb, 6 * kGb);
    CHECK(gate.Update(5 * kGb));
    CHECK(!gate.Update(5 * kGb - 1));
    CHECK(!gate.Update(6 * kGb - 1)); // 5GB と 6GB の間では、前の状態を保つ
    CHECK(gate.Update(6 * kGb));
    CHECK(gate.Update(5 * kGb));
}

TEST(CopyIndexKeepsPdfPages)
{
    CopyIndex index = Sample();
    index.copies.clear();
    for (uint32_t page = 1; page <= 3; ++page) index.pages.push_back({"資料.pdf", 30, false, 7, false, page, 3});
    index.pages.push_back({"資料2.pdf", 40, false, 8, false, 1, 1});
    const std::string text = FormatIndex(index);
    const ParsedIndex parsed = ParseIndex(text);
    CHECK(parsed.status == StateStatus::Ok && parsed.index.pages.size() == 6);
    if (parsed.index.pages.size() != 6) return;
    for (size_t i = 0; i < 6; ++i) {
        const PageInfo &a = index.pages[i], &b = parsed.index.pages[i];
        CHECK(a.name == b.name && a.bytes == b.bytes && a.pdfPage == b.pdfPage && a.pdfPages == b.pdfPages);
    }
    // 行が抜けた記録は使わない
    std::string missing = text;
    missing.replace(missing.find("資料.pdf|2"), std::string_view("資料.pdf|2").size(), "資料.pdf|9");
    CHECK(ParseIndex(missing).status == StateStatus::Damaged);
}
