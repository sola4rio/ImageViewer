#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace iv {

// アプリの版。4つ目は、パッケージの版でだけ使う
struct AppVersion {
    std::array<uint16_t, 4> parts{};
    auto operator<=>(const AppVersion&) const = default;
};

// 「1.2.3」か「1.2.3.0」。それ以外なら空
std::optional<AppVersion> ParseVersion(std::string_view text);
// 4つ目が 0 なら省く
std::string FormatVersion(const AppVersion& version);

enum class UpdateStatus {
    NotInstalled, // インストールせずに起動したので、更新元が分からない
    Unknown,      // まだ確かめていない
    Checking,
    Latest,
    Available,
    Unreachable,  // 確かめられなかった
};

struct UpdateState {
    UpdateStatus status = UpdateStatus::NotInstalled;
    AppVersion latest;       // status が Available のとき
    bool opening = false;    // 更新の画面を開いている
    bool openFailed = false; // 開けなかった
    bool postponed = false;  // 次に起動するまで、帯で知らせない
    bool operator==(const UpdateState&) const = default;
};

// 確かめ終えた後の状態。found は配布元にある版で、分からなければ空
UpdateState AfterCheck(UpdateState state, const AppVersion& current, const std::optional<AppVersion>& found);

} // namespace iv
