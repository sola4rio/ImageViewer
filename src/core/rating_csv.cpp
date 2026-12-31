#include "core/rating_csv.h"

namespace iv {

namespace {

constexpr std::string_view kHeader = "\xEF\xBB\xBFパス,評価\r\n"; // BOM がないと、Excel が文字コードを間違える

void AppendField(std::string& out, std::string_view value)
{
    if (value.find_first_of(",\"\r\n") == std::string_view::npos) {
        out += value;
        return;
    }
    out += '"';
    for (const char c : value) out.append(c == '"' ? 2 : 1, c);
    out += '"';
}

} // namespace

std::string FormatRatingCsv(const std::vector<FolderRecord>& records)
{
    std::string out(kHeader);
    for (const FolderRecord& record : records) {
        AppendField(out, record.path);
        out += ',' + std::to_string(record.rating) + "\r\n";
    }
    return out;
}

} // namespace iv
