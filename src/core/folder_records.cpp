#include "core/folder_records.h"

#include "core/text_lines.h"

#include <algorithm>

namespace iv {

namespace {

constexpr std::string_view kHeader = "ImageViewer-records ";
constexpr unsigned kVersion = 1;

// パス、日時、最後に見たファイルの順
std::optional<FolderRecord> ParseRecord(std::string_view line)
{
    const size_t first = line.find('\t');
    if (first == std::string_view::npos) return std::nullopt;
    const size_t second = line.find('\t', first + 1);
    if (second == std::string_view::npos) return std::nullopt;
    auto path = Unescape(line.substr(0, first)), lastViewed = Unescape(line.substr(second + 1));
    const auto viewedAt = ParseNumber<uint64_t>(line.substr(first + 1, second - first - 1));
    if (!path || path->empty() || !lastViewed || !viewedAt) return std::nullopt;
    return FolderRecord{std::move(*path), *viewedAt, std::move(*lastViewed)};
}

} // namespace

const FolderRecord* FolderRecords::Find(const std::string& key) const
{
    const auto it = records_.find(key);
    return it == records_.end() ? nullptr : &it->second;
}

void FolderRecords::SetViewed(std::string_view path, uint64_t at, std::string lastViewed)
{
    FolderRecord& record = records_[pathKey_(path)];
    record.path = path;
    record.viewedAt = at;
    record.lastViewed = std::move(lastViewed);
}

std::vector<FolderRecord> FolderRecords::History(uint64_t now, uint64_t days) const
{
    std::vector<const FolderRecord*> shown;
    shown.reserve(records_.size());
    for (const auto& [key, record] : records_)
        if (record.viewedAt && !Expired(record.viewedAt, now, days)) shown.push_back(&record);
    std::ranges::stable_sort(shown, [](const FolderRecord* a, const FolderRecord* b) { return a->viewedAt > b->viewedAt; }); // 同じ日時は、パスの順
    std::vector<FolderRecord> history;
    history.reserve(shown.size());
    for (const FolderRecord* record : shown) history.push_back(*record);
    return history;
}

size_t FolderRecords::RemoveExpired(uint64_t now, uint64_t days, const std::function<bool(const std::string& key)>& keep)
{
    return std::erase_if(records_, [&](const auto& item) { return Expired(item.second.viewedAt, now, days) && !keep(item.first); });
}

void FolderRecords::Merge(std::vector<FolderRecord> saved)
{
    for (FolderRecord& record : saved) {
        std::string key = pathKey_(record.path);
        const auto [it, added] = records_.try_emplace(std::move(key));
        if (added || it->second.viewedAt < record.viewedAt) it->second = std::move(record);
    }
}

std::vector<FolderRecord> FolderRecords::All() const
{
    std::vector<FolderRecord> all;
    all.reserve(records_.size());
    for (const auto& [key, record] : records_) all.push_back(record);
    return all;
}

std::string FormatRecords(const std::vector<FolderRecord>& records)
{
    std::string out(kHeader);
    out += std::to_string(kVersion) + '\n';
    for (const FolderRecord& record : records) {
        out += "folder\t";
        AppendEscaped(out, record.path);
        out += '\t' + std::to_string(record.viewedAt) + '\t';
        AppendEscaped(out, record.lastViewed);
        out += '\n';
    }
    out += "end\t" + std::to_string(records.size()) + '\n';
    return out;
}

ParsedRecords ParseRecords(std::string_view text)
{
    auto line = TakeLine(text);
    if (!line || !TakePrefix(*line, kHeader)) return {};
    const auto version = ParseNumber<unsigned>(*line);
    if (!version || *version == 0) return {};
    if (*version > kVersion) return {StateStatus::Newer, {}};

    ParsedRecords result;
    bool ok = true, ended = false;
    while ((line = TakeLine(text))) {
        if (ended) ok = false;
        if (TakePrefix(*line, "folder\t")) {
            if (auto record = ParseRecord(*line)) result.records.push_back(std::move(*record));
            else ok = false;
        } else if (TakePrefix(*line, "end\t")) {
            ended = true;
            ok &= ParseNumber<size_t>(*line) == result.records.size();
        } else {
            ok = false;
        }
    }
    if (ok && ended && text.empty()) result.status = StateStatus::Ok;
    return result;
}

} // namespace iv
