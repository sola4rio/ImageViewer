#pragma once

#include "core/load_error.h"
#include "platform/location.h"

#include <windows.h>

#include <stdexcept>

namespace iv {

LoadError ClassifyError(DWORD code, LocationKind location);

// 利用者向けの文言とは別に、API 名、エラーコード、対象のパスをログに残す。
void LogFailure(const char* api, DWORD code, const wchar_t* path = nullptr) noexcept;

// 読み込みの失敗。利用者に示す理由を持つ。
class LoadFailure : public std::runtime_error {
public:
    LoadFailure(LoadError reason, const char* api) : std::runtime_error(api), reason_(reason) {}
    LoadError Reason() const { return reason_; }

private:
    LoadError reason_;
};

} // namespace iv
