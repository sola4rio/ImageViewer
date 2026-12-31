#pragma once

#include "platform/win_error.h"
#include "ui/resource.h"

#include <windows.h>

#include <exception>
#include <initializer_list>
#include <optional>
#include <string>

namespace iv {

inline std::wstring LoadText(UINT id)
{
    const wchar_t* text = nullptr;
    const int length = LoadStringW(GetModuleHandleW(nullptr), id, reinterpret_cast<wchar_t*>(&text), 0);
    return length > 0 ? std::wstring(text, static_cast<size_t>(length)) : std::wstring();
}

// {0} などを、値に置き換える。
inline std::wstring FormatText(UINT id, std::initializer_list<std::wstring> values)
{
    std::wstring text = LoadText(id);
    int number = 0;
    for (const std::wstring& value : values) {
        const std::wstring mark = L"{" + std::to_wstring(number++) + L"}";
        if (const size_t at = text.find(mark); at != std::wstring::npos) text.replace(at, mark.size(), value);
    }
    return text;
}

// ウィンドウの状態を GWLP_USERDATA に持つ共通部分。
// Derived は std::optional<LRESULT> OnMessage(UINT, WPARAM, LPARAM) を持つ。
template <class Derived>
class Window {
public:
    HWND Handle() const { return hwnd_; }

protected:
    Window() = default;
    ~Window()
    {
        if (!hwnd_) return;
        SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0); // 破棄中の Derived にメッセージを渡さない
        DestroyWindow(hwnd_);
    }
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    void Create(const wchar_t* className, const wchar_t* title, DWORD style, DWORD exStyle, HWND parent, int width, int height)
    {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP));
        wc.lpszClassName = className;
        if (!RegisterClassExW(&wc)) {
            const DWORD code = GetLastError();
            if (code != ERROR_CLASS_ALREADY_EXISTS) Fail("RegisterClassExW", code);
        }
        const int position = parent ? 0 : CW_USEDEFAULT;
        if (!CreateWindowExW(exStyle, className, title, style, position, position, width, height, parent, nullptr, wc.hInstance,
                             static_cast<Derived*>(this)))
            Fail("CreateWindowExW", GetLastError());
    }

    HWND hwnd_ = nullptr;

private:
    [[noreturn]] static void Fail(const char* api, DWORD code)
    {
        LogFailure(api, code);
        throw std::runtime_error(api);
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) noexcept
    {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            auto* self = static_cast<Derived*>(create->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<Derived*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self && message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->hwnd_ = nullptr;
        } else if (self) {
            try {
                if (const std::optional<LRESULT> result = self->OnMessage(message, wParam, lParam)) return *result;
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0);
            } catch (...) {
                LogFailure("window procedure: unknown exception", 0);
            }
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
};

} // namespace iv
