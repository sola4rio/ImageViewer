#pragma once

#include "core/app_update.h"

#include <optional>
#include <string>
#include <string_view>

namespace iv {

// 更新元の .appinstaller のパス。folder は実行ファイルのある場所で、パッケージに入れたファイル(scripts/package.ps1)から読む。
// インストールした版でなければ空
std::wstring FindUpdateSource(const std::wstring& folder);

// .appinstaller が示す版。このアプリのものでないか、壊れていれば空
std::optional<AppVersion> ParseInstaller(std::string_view xml);
// 読めなければ空(ログに残す)。応答しない場所では長くかかるので、ワーカーから呼ぶ
std::optional<AppVersion> ReadInstallerVersion(const std::wstring& installer);

// Windows のアプリ インストーラーで開く。ワーカーから呼ぶ。開けなければ false(ログに残す)
bool OpenInstaller(const std::wstring& installer);

} // namespace iv
