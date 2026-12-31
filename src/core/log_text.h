#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// 調査用ログの書式と、消す順番(docs/behavior.md 11章)
namespace iv {

struct LogTime {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, millisecond = 0;
};

// 改行で終わる1行。制御文字は「?」に変え、長すぎる分は切る
std::string LogLine(const LogTime& time, uint32_t thread, std::string_view text);
// 複数行の設定などを、1行にまとめる
std::string OneLine(std::string_view text);

// 「ImageViewer-20261231-095959-001.log」。part は、同じ秒に作ったときに増やす。名前の順が、作った順になる
std::string LogFileName(const LogTime& time, int part);
inline constexpr int kLastLogPart = 999;
// 同じ秒のログが names にあれば、その次の番号。消えて空いた番号を使うと、名前の順が作った順でなくなる
int NextLogPart(const std::vector<std::string>& names, const LogTime& time);
bool IsLogFileName(std::string_view name);
// keep 個だけ残すために消すもの。今書いている current は、時計が戻っていても消さない
std::vector<std::string> OldLogs(std::vector<std::string> names, std::string_view current, size_t keep);

} // namespace iv
