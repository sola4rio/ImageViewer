#pragma once
#include <cstdint>
#include <vector>

namespace proto {

struct FolderInfo {
    std::vector<uint64_t> rawBytes; // ページごとの元ファイルのサイズ
    uint32_t representative = 0;
    std::vector<uint64_t> decodedBytes; // 展開後の大きさ。空か 0 なら未確認
};

struct Budgets {
    uint64_t representativeDecoded = 0;
    uint64_t currentDecoded = 0;
    uint64_t raw = 0;
};

// 上限の合計を 1 : 1 : 1.5 : 0.5(その他)で分ける。
Budgets SplitBudget(uint64_t totalBytes);

struct PlanItem {
    uint32_t folder = 0;
    uint32_t page = 0;
    bool decode = false;  // 展開済みを保持する
    bool keepRaw = false; // 元ファイルを保持する
    bool reduced = false; // 縦横を半分にして展開する
    bool operator==(const PlanItem&) const = default;
};

struct Position {
    uint32_t folder = 0;
    uint32_t page = 0;
    int direction = 1; // 直前のめくり方向
    bool settled = false; // めくりが止まっている
};

// 仕様書 6.3 の優先順位で、上限に収まる先読み対象を並べる。
// 表示中のページは上限に関係なく必ず先頭に入る。
// 前後 2 枚を用意できないほど上限が小さいときは、動作仕様 4.2.1 の順で割り当てる。
// decodedBytesPerPage は、大きさが未確認のページに使う見積もり(画面いっぱいの大きさ)。
std::vector<PlanItem> BuildPlan(const std::vector<FolderInfo>& folders, const Position& position,
                                uint64_t decodedBytesPerPage, const Budgets& budgets);

} // namespace proto
