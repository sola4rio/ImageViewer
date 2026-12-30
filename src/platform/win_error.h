#pragma once

#include "core/load_error.h"

#include <windows.h>

#include <stdexcept>
#include <string>

namespace iv {

enum class LocationKind { Fixed, Removable, Network };

// 応答を待つことがあるので、UI スレッドから呼ばない。
LocationKind GetLocationKind(const std::wstring& path);

LoadError ClassifyError(DWORD code, LocationKind location);

// 利用者向けの文言とは別に、API 名とエラーコードを残す。
void LogFailure(const char* api, DWORD code) noexcept;

// 読み込みの失敗。利用者に示す理由を持つ。
class LoadFailure : public std::runtime_error {
public:
    LoadFailure(LoadError reason, const char* api) : std::runtime_error(api), reason_(reason) {}
    LoadError Reason() const { return reason_; }

private:
    LoadError reason_;
};

} // namespace iv
