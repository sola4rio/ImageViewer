#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace iv {

struct PlanPage {
    static constexpr size_t kOwnFile = SIZE_MAX;

    uint64_t fileBytes = 0;     // 元ファイルを共有するページにも、全体の大きさを入れる
    uint64_t decodedBytes = 0; // 展開後の大きさ。0 なら未確認
    bool notDownloaded = false; // 読むとダウンロードが始まる
    size_t sharedWith = kOwnFile; // 同じ PDF の最初のページ。元ファイルは、1回だけ数える
};

struct PlanFolder {
    std::vector<PlanPage> pages;
    size_t representative = 0;
};

struct PlanBudget {
    uint64_t representative = 0; // 展開済み: 代表画像
    uint64_t current = 0;        // 展開済み: 表示中のフォルダー
    uint64_t file = 0;           // 元ファイル
};

// 上限を 1 : 1 : 1.5 : 0.5(その他)で分ける(docs/spec.md 6.2)。
PlanBudget SplitBudget(uint64_t limit);

struct PlanPosition {
    size_t folder = 0;
    size_t page = 0;
    int direction = 1;   // 直前のめくり方向
    bool settled = true; // めくりが止まっている
};

struct PlanItem {
    size_t folder = 0;
    size_t page = 0;
    bool decode = false;   // 展開済みを保持する
    bool keepFile = false; // 元ファイルを保持する
    bool reduced = false;  // 縦横を半分にして展開する
    bool operator==(const PlanItem&) const = default;
};

struct Plan {
    std::vector<PlanItem> items; // 優先順
    bool hasCurrent = false;     // 先頭が表示中のページ。上限を超えても展開する
    bool reduced = false;        // 枠が足りず、画質を下げている
};

// 小さな画像が大量にあるフォルダーで、計画と実行が重くならないようにする。
inline constexpr size_t kMaxPlanItems = 4000;

// docs/spec.md 6.3 の優先順位で、枠に収まる対象を並べる。枠が少ないときは docs/behavior.md 4.2.1 に従う。
// unknownBytes は、展開後の大きさが未確認のページに使う見積もり。
// keepReduced は、前の計画で画質を下げ、まだめくりが止まっていないとき true。
// 対象は、先頭から shown 件まで。残りは絞り込みで隠れている。
Plan BuildPlan(const std::vector<PlanFolder>& folders, const PlanPosition& position, uint64_t unknownBytes,
               const PlanBudget& budget, bool keepReduced = false, size_t shown = SIZE_MAX);

// 一覧モードで見えている範囲。
struct ListPosition {
    size_t first = 0;
    size_t count = 0;
    size_t selected = 0;
};

// 一覧モードの間の計画。見えているタイルの代表画像、選んでいるフォルダーの前後2枚、見えている範囲に近い代表画像の順。
Plan BuildListPlan(const std::vector<PlanFolder>& folders, const ListPosition& position, uint64_t unknownBytes, const PlanBudget& budget,
                   size_t shown = SIZE_MAX);

} // namespace iv
