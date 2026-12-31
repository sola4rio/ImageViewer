#include "core/folder_records.h"

#include "core/text_lines.h"

#include <algorithm>
#include <utility>

namespace iv {

namespace {

constexpr std::string_view kHeader = "ImageViewer-records ";
constexpr unsigned kVersion = 4; // 2 で stretch、3 で rating、4 で mark を加えた
constexpr std::string_view kStretch = "stretch", kRating = "rating=", kMark = "mark=";

bool Before(const FileMark& mark, std::string_view name) { return mark.name < name; }

// 大きさ、更新日時、名前の順
std::optional<FileMark> ParseMark(std::string_view field)
{
    const size_t first = field.find(','), second = first == std::string_view::npos ? first : field.find(',', first + 1);
    if (second == std::string_view::npos) return std::nullopt;
    const auto bytes = ParseNumber<uint64_t>(field.substr(0, first)), modified = ParseNumber<uint64_t>(field.substr(first + 1, second - first - 1));
    auto name = Unescape(field.substr(second + 1));
    if (!bytes || !modified || !name || name->empty()) return std::nullopt;
    return FileMark{std::move(*name), *bytes, *modified};
}

// パス、日時、最後に見たファイル、利用者が決めたことの順。最後は、あるものだけを書く
std::optional<FolderRecord> ParseRecord(std::string_view line)
{
    const auto next = [&line]() -> std::optional<std::string_view> {
        if (!line.data()) return std::nullopt;
        const size_t end = line.find('\t');
        const std::string_view field = line.substr(0, end);
        line = end == std::string_view::npos ? std::string_view() : line.substr(end + 1);
        return field;
    };
    const auto pathField = next(), timeField = next(), nameField = next();
    if (!nameField) return std::nullopt;
    auto path = Unescape(*pathField), lastViewed = Unescape(*nameField);
    const auto viewedAt = ParseNumber<uint64_t>(*timeField);
    if (!path || path->empty() || !lastViewed || !viewedAt) return std::nullopt;
    FolderRecord record{std::move(*path), *viewedAt, std::move(*lastViewed)};
    while (auto field = next()) {
        if (*field == kStretch) {
            record.stretch = true;
        } else if (TakePrefix(*field, kRating)) {
            const auto rating = ParseNumber<int>(*field);
            if (!rating || *rating < 1 || *rating > kMaxRating) return std::nullopt;
            record.rating = *rating;
        } else if (TakePrefix(*field, kMark)) {
            auto mark = ParseMark(*field);
            if (!mark || (!record.marks.empty() && record.marks.back().name >= mark->name)) return std::nullopt; // 名前の順に書いてある
            record.marks.push_back(std::move(*mark));
        } else {
            return std::nullopt;
        }
    }
    return record;
}

void Forget(FolderRecord& record)
{
    record.viewedAt = 0;
    record.lastViewed.clear();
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

void FolderRecords::SetStretch(std::string_view path, bool stretch)
{
    FolderRecord& record = records_[pathKey_(path)];
    if (record.path.empty()) record.path = path;
    record.stretch = stretch;
}

void FolderRecords::SetRating(std::string_view path, int rating)
{
    FolderRecord& record = records_[pathKey_(path)];
    if (record.path.empty()) record.path = path;
    record.rating = rating;
}

const std::vector<FileMark>& FolderRecords::Marks(const std::string& key) const
{
    static const std::vector<FileMark> none;
    const FolderRecord* record = Find(key);
    return record ? record->marks : none;
}

bool FolderRecords::Marked(const std::string& key, std::string_view name) const
{
    const std::vector<FileMark>& marks = Marks(key);
    const auto it = std::lower_bound(marks.begin(), marks.end(), name, Before);
    return it != marks.end() && it->name == name;
}

bool FolderRecords::ToggleMark(std::string_view path, FileMark mark)
{
    FolderRecord& record = records_[pathKey_(path)];
    if (record.path.empty()) record.path = path;
    const auto it = std::lower_bound(record.marks.begin(), record.marks.end(), std::string_view(mark.name), Before);
    if (it != record.marks.end() && it->name == mark.name) {
        record.marks.erase(it);
        return false;
    }
    record.marks.insert(it, std::move(mark));
    return true;
}

void FolderRecords::RemoveMarks(const std::string& key, const std::vector<std::string>& names)
{
    const auto it = records_.find(key);
    if (it == records_.end() || names.empty()) return;
    std::vector<std::string_view> sorted(names.begin(), names.end());
    std::ranges::sort(sorted);
    std::erase_if(it->second.marks, [&](const FileMark& mark) { return std::ranges::binary_search(sorted, std::string_view(mark.name)); });
}

size_t FolderRecords::ClearMarks(const std::string& key)
{
    const auto it = records_.find(key);
    return it == records_.end() ? 0 : std::exchange(it->second.marks, {}).size();
}

size_t FolderRecords::KeepMarks(const std::string& key, const std::vector<PageInfo>& pages)
{
    const auto it = records_.find(key);
    if (it == records_.end() || it->second.marks.empty()) return 0; // ほとんどのフォルダーは、ここで終わる
    std::vector<std::string_view> names;
    names.reserve(pages.size());
    for (const PageInfo& page : pages) names.push_back(page.name);
    std::ranges::sort(names);
    return std::erase_if(it->second.marks, [&](const FileMark& mark) { return !std::ranges::binary_search(names, std::string_view(mark.name)); });
}

std::vector<FolderRecord> FolderRecords::Rated() const
{
    std::vector<FolderRecord> rated;
    for (const auto& [key, record] : records_)
        if (record.rating) rated.push_back(record);
    return rated;
}

void FolderRecords::ResetPosition(const std::string& key)
{
    if (const auto it = records_.find(key); it != records_.end()) it->second.lastViewed.clear();
}

void FolderRecords::Remove(const std::string& key)
{
    const auto it = records_.find(key);
    if (it == records_.end()) return;
    if (it->second.HasChoices()) Forget(it->second);
    else records_.erase(it);
}

void FolderRecords::Clear()
{
    std::erase_if(records_, [](const auto& item) { return !item.second.HasChoices(); });
    for (auto& [key, record] : records_) Forget(record);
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
    size_t removed = 0;
    for (auto it = records_.begin(); it != records_.end();) {
        FolderRecord& record = it->second;
        if (!Expired(record.viewedAt, now, days) || (record.HasChoices() && record.viewedAt == 0) || keep(it->first)) {
            ++it;
            continue;
        }
        ++removed;
        if (record.HasChoices()) Forget(record);
        else {
            it = records_.erase(it);
            continue;
        }
        ++it;
    }
    return removed;
}

void FolderRecords::Merge(std::vector<FolderRecord> saved)
{
    for (FolderRecord& record : saved) {
        std::string key = pathKey_(record.path);
        const auto [it, added] = records_.try_emplace(std::move(key));
        const bool stretch = it->second.stretch || record.stretch;
        const int rating = it->second.rating ? it->second.rating : record.rating;
        std::vector<FileMark> marks = std::move(it->second.marks);
        for (FileMark& mark : record.marks) {
            const auto at = std::lower_bound(marks.begin(), marks.end(), std::string_view(mark.name), Before);
            if (at == marks.end() || at->name != mark.name) marks.insert(at, std::move(mark));
        }
        if (added || it->second.viewedAt < record.viewedAt) it->second = std::move(record);
        it->second.stretch = stretch;
        it->second.rating = rating;
        it->second.marks = std::move(marks);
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
        if (record.stretch) out.append(1, '\t').append(kStretch);
        if (record.rating) out.append(1, '\t').append(kRating).append(std::to_string(record.rating));
        for (const FileMark& mark : record.marks) {
            out.append(1, '\t').append(kMark).append(std::to_string(mark.bytes) + ',' + std::to_string(mark.modified) + ',');
            AppendEscaped(out, mark.name);
        }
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
