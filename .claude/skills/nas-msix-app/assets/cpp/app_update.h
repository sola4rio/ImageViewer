// 新しい版を、NAS の .appinstaller で確かめる。画面には触らない。
#pragma once

#include <windows.h>

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace app_update {

// 4つ目は、パッケージの版でだけ使う
struct Version {
    std::array<uint16_t, 4> parts{};
    auto operator<=>(const Version&) const = default;
};

// 失敗の記録先。path は空のことがある
using LogFailure = void (*)(const char* api, DWORD code, const wchar_t* path);

// 「1.2.3」か「1.2.3.0」。それ以外なら空
std::optional<Version> ParseVersion(std::string_view text);
// 4つ目が 0 なら省く
std::string FormatVersion(const Version& version);

// 更新元の .appinstaller のパス。folder は実行ファイルのある場所で、パッケージに入れた update-source.txt から読む。
// インストールした版でなければ空
std::wstring FindSource(const std::wstring& folder, LogFailure log = nullptr);

// .appinstaller が示す版。このアプリのものでないか、壊れていれば空
std::optional<Version> ParseInstaller(std::string_view xml);

// 読めなければ空。応答しない NAS では長くかかるので、必ずワーカースレッドから呼ぶ
std::optional<Version> ReadInstallerVersion(const std::wstring& installer, LogFailure log = nullptr);

// Windows のアプリ インストーラーで開く。ワーカースレッドから呼ぶ。開けなければ false
bool OpenInstaller(const std::wstring& installer, LogFailure log = nullptr);

} // namespace app_update
