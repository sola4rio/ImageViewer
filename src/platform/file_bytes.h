#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <new>
#include <vector>

namespace iv {

// 大きな領域を OS から直接確保し、手放したらすぐに返す。
// 標準のヒープは、1MB 弱の領域を解放した後も抱え続けるため、先読みの集計と実際の消費がずれる。
template <class T>
struct PageAllocator {
    using value_type = T;

    PageAllocator() = default;
    template <class U>
    PageAllocator(const PageAllocator<U>&) {}

    T* allocate(size_t count)
    {
        if (count > SIZE_MAX / sizeof(T)) throw std::bad_array_new_length();
        if (!IsLarge(count)) return static_cast<T*>(::operator new(count * sizeof(T)));
        void* memory = VirtualAlloc(nullptr, count * sizeof(T), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!memory) throw std::bad_alloc();
        return static_cast<T*>(memory);
    }
    void deallocate(T* memory, size_t count) noexcept
    {
        if (IsLarge(count)) VirtualFree(memory, 0, MEM_RELEASE);
        else ::operator delete(memory);
    }
    template <class U>
    bool operator==(const PageAllocator<U>&) const { return true; }

private:
    static bool IsLarge(size_t count) { return count * sizeof(T) >= 64 * 1024; } // VirtualAlloc の割り当て単位
};

using FileBytes = std::vector<uint8_t, PageAllocator<uint8_t>>;

} // namespace iv