// 別プロセスのアプリを、UI Automation とメッセージで操作する。マウスは動かさない。
#pragma once

#include "temp_folder.h"

#include <windows.h>

#include <shlobj.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace iv::test {

template <class Condition>
bool WaitUntil(Condition condition, std::chrono::milliseconds timeout = std::chrono::seconds(10))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5)); // 条件を確かめる間隔
    }
    return true;
}

class App {
public:
    // 一覧は、利用者のデータではなく state に保存する。
    App(const wchar_t* path, const TempFolder& state)
    {
        STARTUPINFOW startup{sizeof startup};
        std::wstring command = L"\"" + std::wstring(path) + L"\" --data-folder \"" + state.Path().wstring() + L"\"";
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process_))
            throw std::runtime_error("CreateProcessW");
        if (!WaitUntil([this] { return FindWindowOfProcess() != nullptr; })) throw std::runtime_error("window not found");
    }
    ~App()
    {
        if (IsRunning()) TerminateProcess(process_.hProcess, 99); // 自分が起動したものだけを止める
        CloseHandle(process_.hThread);
        CloseHandle(process_.hProcess);
    }
    App(const App&) = delete;
    App& operator=(const App&) = delete;

    HWND Main() const { return main_; }
    HWND View() const { return FindWindowExW(main_, nullptr, L"ImageViewerView", nullptr); }
    HWND Tiles() const { return FindWindowExW(FindWindowExW(main_, nullptr, L"ImageViewerTiles", nullptr), nullptr, L"SysListView32", nullptr); }
    bool ListShown() const { return IsWindowVisible(Tiles()) != FALSE; }
    HWND Bar() const { return FindWindowExW(main_, nullptr, L"ImageViewerBar", nullptr); }
    HWND Toolbar() const { return FindWindowExW(Bar(), nullptr, L"ToolbarWindow32", nullptr); }
    std::wstring ViewText() const { return Text(View()); }
    std::wstring PageText() const { return Text(FindWindowExW(Toolbar(), nullptr, L"Static", nullptr)); }
    std::wstring ZoomText() const
    {
        const HWND page = FindWindowExW(Toolbar(), nullptr, L"Static", nullptr);
        return Text(FindWindowExW(Toolbar(), page, L"Static", nullptr));
    }
    HANDLE Process() const { return process_.hProcess; }
    bool IsRunning() const { return WaitForSingleObject(process_.hProcess, 0) == WAIT_TIMEOUT; }

    void Key(WPARAM key) const
    {
        const HWND target = ListShown() ? Tiles() : View();
        PostMessageW(target, WM_KEYDOWN, key, 1);
        PostMessageW(target, WM_KEYUP, key, static_cast<LPARAM>(0xC0000001));
    }

    void Drop(const std::wstring& path) const { Drop(std::vector<std::wstring>{path}); }
    // エクスプローラーからのドロップと同じメッセージを送る。
    void Drop(const std::vector<std::wstring>& paths) const
    {
        std::wstring list;
        for (const std::wstring& path : paths) list += path + L'\0';
        const size_t bytes = sizeof(DROPFILES) + (list.size() + 1) * sizeof(wchar_t);
        const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
        if (!memory) throw std::bad_alloc();
        auto* files = static_cast<DROPFILES*>(GlobalLock(memory));
        files->pFiles = sizeof(DROPFILES);
        files->fWide = TRUE;
        memcpy(files + 1, list.data(), list.size() * sizeof(wchar_t));
        GlobalUnlock(memory);
        if (!PostMessageW(main_, WM_DROPFILES, reinterpret_cast<WPARAM>(memory), 0)) {
            GlobalFree(memory);
            throw std::runtime_error("PostMessageW(WM_DROPFILES)");
        }
    }

    // 終了コードを返す。10 秒以内に終わらなければ -1
    int Close() const
    {
        PostMessageW(main_, WM_CLOSE, 0, 0);
        DWORD code = 0;
        if (WaitForSingleObject(process_.hProcess, 10000) != WAIT_OBJECT_0 || !GetExitCodeProcess(process_.hProcess, &code)) return -1;
        return static_cast<int>(code);
    }

private:
    static std::wstring Text(HWND window)
    {
        std::wstring text(1024, L'\0');
        text.resize(static_cast<size_t>(SendMessageW(window, WM_GETTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()))));
        return text;
    }

public:
    DWORD ProcessId() const { return process_.dwProcessId; }

private:
    HWND FindWindowOfProcess()
    {
        HWND window = nullptr;
        while ((window = FindWindowExW(nullptr, window, L"ImageViewerMain", nullptr)) != nullptr) {
            DWORD id = 0;
            GetWindowThreadProcessId(window, &id);
            if (id == process_.dwProcessId && IsWindowVisible(window)) return main_ = window;
        }
        return nullptr;
    }

    PROCESS_INFORMATION process_{};
    HWND main_ = nullptr;
};

// 名前で見つけたボタンを、読み上げソフトと同じ方法で押す。
class Automation {
public:
    Automation()
    {
        if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation_))))
            throw std::runtime_error("CUIAutomation");
    }

    Microsoft::WRL::ComPtr<IUIAutomationElement> Find(HWND root, const wchar_t* name) const
    {
        Microsoft::WRL::ComPtr<IUIAutomationElement> window, element;
        if (FAILED(automation_->ElementFromHandle(root, &window))) return nullptr;
        VARIANT value{};
        value.vt = VT_BSTR;
        value.bstrVal = SysAllocString(name);
        Microsoft::WRL::ComPtr<IUIAutomationCondition> condition;
        const HRESULT hr = automation_->CreatePropertyCondition(UIA_NamePropertyId, value, &condition);
        VariantClear(&value);
        if (FAILED(hr) || FAILED(window->FindFirst(TreeScope_Descendants, condition.Get(), &element))) return nullptr;
        return element;
    }

    bool Press(HWND root, const wchar_t* name) const
    {
        const auto element = Find(root, name);
        Microsoft::WRL::ComPtr<IUIAutomationInvokePattern> invoke;
        return element && SUCCEEDED(element->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&invoke))) && invoke &&
               SUCCEEDED(invoke->Invoke());
    }

    std::wstring NameOf(HWND window) const
    {
        Microsoft::WRL::ComPtr<IUIAutomationElement> element;
        BSTR name = nullptr;
        if (FAILED(automation_->ElementFromHandle(window, &element)) || FAILED(element->get_CurrentName(&name))) return {};
        const std::wstring text(name ? name : L"");
        SysFreeString(name);
        return text;
    }

    bool IsEnabled(HWND root, const wchar_t* name) const
    {
        BOOL enabled = FALSE;
        const auto element = Find(root, name);
        return element && SUCCEEDED(element->get_CurrentIsEnabled(&enabled)) && enabled;
    }

private:
    Microsoft::WRL::ComPtr<IUIAutomation> automation_;
};

} // namespace iv::test
