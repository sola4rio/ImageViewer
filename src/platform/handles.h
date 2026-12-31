// 解放関数の違いを型で区別する RAII ラッパー
#pragma once

#include <windows.h>

#include <utility>

namespace iv {

struct FileHandleTraits {
    using Type = HANDLE;
    static bool Valid(HANDLE h) { return h != nullptr && h != INVALID_HANDLE_VALUE; }
    static void Close(HANDLE h) { CloseHandle(h); }
};

struct FindHandleTraits {
    using Type = HANDLE;
    static bool Valid(HANDLE h) { return h != nullptr && h != INVALID_HANDLE_VALUE; }
    static void Close(HANDLE h) { FindClose(h); }
};

template <class T>
struct GdiObjectTraits {
    using Type = T;
    static bool Valid(T h) { return h != nullptr; }
    static void Close(T h) { DeleteObject(h); }
};

struct MemoryDcTraits {
    using Type = HDC;
    static bool Valid(HDC h) { return h != nullptr; }
    static void Close(HDC h) { DeleteDC(h); }
};

struct MenuTraits {
    using Type = HMENU;
    static bool Valid(HMENU h) { return h != nullptr; }
    static void Close(HMENU h) { DestroyMenu(h); }
};

template <class Traits>
class Unique {
public:
    using Type = typename Traits::Type;

    Unique() = default;
    explicit Unique(Type value) : value_(value) {}
    Unique(Unique&& other) noexcept : value_(other.Release()) {}
    Unique& operator=(Unique&& other) noexcept
    {
        if (this != &other) Reset(std::exchange(other.value_, Type{}));
        return *this;
    }
    ~Unique() { Reset(); }

    // 解放を呼び出し側に任せる
    [[nodiscard]] Type Release() { return std::exchange(value_, Type{}); }
    Type Get() const { return value_; }
    explicit operator bool() const { return Traits::Valid(value_); }
    void Reset(Type value = Type{})
    {
        if (Traits::Valid(value_)) Traits::Close(value_);
        value_ = value;
    }

private:
    Type value_{};
};

using UniqueHandle = Unique<FileHandleTraits>; // CloseHandle
using UniqueFind = Unique<FindHandleTraits>;   // FindClose
using UniqueFont = Unique<GdiObjectTraits<HFONT>>;
using UniqueBitmap = Unique<GdiObjectTraits<HBITMAP>>;
using UniqueMemoryDc = Unique<MemoryDcTraits>; // DeleteDC
using UniqueMenu = Unique<MenuTraits>; // DestroyMenu

} // namespace iv
