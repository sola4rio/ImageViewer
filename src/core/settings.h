#pragma once

#include "core/folder_order.h"
#include "core/layout.h"
#include "core/saved_state.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iv {

// 利用者が変える値(docs/spec.md 2.3、4.3)
struct Settings {
    uint64_t memoryMb = 0; // 先読みに使うメモリの上限。0 なら搭載メモリから決める
    bool copy = true;      // 画像を手元に複製する。オフでも、既にある複製は使う
    std::string copyFolder; // 複製先。UTF-8。空ならアプリの保存領域
    uint64_t copyGb = 50, copyDays = 14;
    bool shrink = false; // 複製を縮小する
    std::vector<std::string> oldFolders; // 前の複製先。複製を消し終えるまで残す
    FolderOrder order = FolderOrder::Manual; // 一覧の並び順。設定画面ではなく、一覧で選ぶ
    uint64_t historyDays = 30; // 履歴を残す日数
    uint64_t logMb = 10, logFiles = 10; // 調査用ログの、1ファイルの上限と個数。設定画面には出さず、次の起動から使う
    Size shrinkSize; // 複製を収める大きさ。空なら、まだ選んでいない
    int keepRating = 4; // 評価がこれ以上のフォルダーの複製は、期限を過ぎても残す。0 なら残さない
    std::string openFolder; // フォルダーの選択画面を開く場所。UTF-8。空なら Windows に任せる
    bool operator==(const Settings&) const = default;
};

// 入力できる範囲(docs/behavior.md 9章)
struct Range {
    uint64_t min, max;
    bool Contains(uint64_t value) const { return value >= min && value <= max; }
};
inline constexpr Range kCopyGbRange{1, 500}, kCopyDaysRange{1, 365}, kHistoryDaysRange{1, 365}, kShrinkSideRange{320, 16384}, kLogMbRange{1, 100}, kLogFilesRange{1, 100};
// 512MB から、搭載メモリの半分まで
Range MemoryMbRange(uint64_t installed);

// 複製を収める大きさ。大きさを選べなかった版で縮小をオンにしていれば、そのときの 1920x1080
Size ShrinkArea(const Settings& settings);
struct ShrinkChoice {
    Size size;
    bool monitor = false; // 接続中のモニター
    bool operator==(const ShrinkChoice&) const = default;
};
// 設定画面で選べる大きさ。接続中のモニターを大きい順に並べ、続けて一般的な大きさを並べる
std::vector<ShrinkChoice> ShrinkChoices(const std::vector<Size>& monitors);

// 数値を選ぶスライダーの刻み。範囲の両端と、その間の step の倍数を選べる
struct SliderScale {
    Range range;
    uint64_t step;
    size_t Last() const; // 最後の位置。最初は 0
    uint64_t ValueAt(size_t position) const;
    size_t PositionOf(uint64_t value) const; // 一番近い位置
};

// 入力した文字を数にする。数でないか、範囲の外なら空
std::optional<uint64_t> ParseAmount(std::string_view text, Range range);

struct ParsedSettings {
    StateStatus status = StateStatus::Damaged;
    Settings settings; // Ok のときだけ。範囲の外の値は、範囲に収める
};

// UTF-8 のテキスト。1行に1項目で、値はタブで区切る。知らない項目は読み飛ばし、ない項目は初期値にする。
std::string FormatSettings(const Settings& settings);
ParsedSettings ParseSettings(std::string_view text);

// 同じ場所か、一方がもう一方の中にある。書き方をそろえたパス(PathKey)で比べる
bool FoldersOverlap(std::string_view a, std::string_view b);

// 選択画面で picked を選んだ後、次に開く場所。親フォルダーか、親のないドライブや共有の直下なら、その場所
std::string NextOpenFolder(std::string_view picked);

} // namespace iv
