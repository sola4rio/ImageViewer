#pragma once

#include <cstdint>
#include <string>

namespace iv {

// どちらの関数も応答を待つことがあるので、UI スレッドから呼ばない。

enum class LocationKind { Fixed, Removable, Network };
LocationKind GetLocationKind(const std::wstring& path);

// 保存場所の種類に応じた、同時に読む数(docs/behavior.md 2.2)
int ReadConcurrency(const std::wstring& path);

// 手元に複製する保存場所か。ネットワークと、取り外せるドライブ(USB 接続のハードディスクも含む)
bool IsExternalLocation(const std::wstring& path);

// 同時に読む数を分ける単位。サーバーかドライブの名前を小文字で返す。パスだけで決め、応答を待たない
std::wstring ConnectionName(const std::wstring& path);

struct MemoryStatus {
    uint64_t installed = 0;
    uint64_t available = 0;
};
MemoryStatus GetMemoryStatus();

} // namespace iv
