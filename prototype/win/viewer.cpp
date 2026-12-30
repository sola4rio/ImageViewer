// 試作B・C: 先読みしながらめくるビューワと、その自動計測。
#include "loader.h"
#include "stats.h"

#include <windowsx.h>

#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_4.h>
#include <psapi.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>

using Microsoft::WRL::ComPtr;
using namespace proto;

namespace {

constexpr UINT kMsgDecoded = WM_APP + 1;     // wParam = key
constexpr UINT kMsgOutOfMemory = WM_APP + 2; // wParam = 失敗した計画の世代番号
constexpr UINT kMsgPreupload = WM_APP + 3;
constexpr UINT kMsgKey = WM_APP + 4;         // wParam = 仮想キー、lParam = 入力時刻(QPC)
constexpr UINT kMsgMeasured = WM_APP + 7;     // 画像の大きさが分かった
constexpr UINT_PTR kRestoreTimer = 1;
constexpr UINT_PTR kMeasureTimer = 2; // 大きさの反映を 100ms 分まとめる
constexpr UINT_PTR kSettleTimer = 3;  // めくりが止まったことを知る
constexpr UINT kMsgSync = WM_APP + 5;        // lParam = イベント。先に積まれた入力の処理完了を知らせる
constexpr UINT kMsgSample = WM_APP + 6;      // lParam = GpuUsage*

int64_t Now()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

double ToMs(int64_t ticks)
{
    static const int64_t frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    return ticks * 1000.0 / frequency;
}

struct Options {
    std::wstring root;
    std::wstring test = L"none";
    std::wstring csv;
    uint32_t width = 1920, height = 1080;
    uint64_t budgetMb = 0; // 0 なら搭載メモリの 25%(最大 4GB)
    uint64_t jobMb = 0;
    int cycles = 100;
    double intervalMs = 33; // hold でめくる間隔
    uint32_t count = 0;     // hold でめくる枚数。0 なら最後まで
    UINT sync = 1;          // 0 なら画面の更新を待たない
    unsigned threads = 0; // 0 なら論理コア数 - 1
    bool bench = false;
};

struct Record {
    uint32_t folder, page;
    bool hit;          // 入力の時点で展開済みだった
    double latencyMs;  // 入力から、画像か「読み込み中」の描画完了まで
    double shownMs;    // 入力から、画像の描画完了まで。表示前に離れたら -1
    bool merged = false;  // 溜まった入力としてまとめられ、このページは描かれなかった
    bool reduced = false; // 画質を下げた画像を出した
};

struct GpuUsage { uint64_t bytes = 0; };

class App {
public:
    App(const Options& options, std::vector<Folder> folders)
        : options_(options), budget_(options.budgetMb << 20)
    {
        for (const auto& f : folders) {
            FolderInfo info;
            for (const auto& p : f.pages) info.rawBytes.push_back(p.fileBytes);
            info.decodedBytes.resize(info.rawBytes.size());
            native_.emplace_back(info.rawBytes.size());
            info_.push_back(std::move(info));
        }
        if (budget_ == 0) {
            MEMORYSTATUSEX memory{sizeof memory};
            GlobalMemoryStatusEx(&memory);
            budget_ = std::min<uint64_t>(memory.ullTotalPhys / 4, 4ull << 30);
        }
        CreateWindows();
        CreateGraphics();
        const unsigned cores = std::max(2u, std::thread::hardware_concurrency());
        const HWND hwnd = hwnd_;
        loader_ = std::make_unique<Loader>(std::move(folders), options_.threads ? options_.threads : cores - 1,
            Loader::Callbacks{[hwnd](uint64_t key) { PostMessageW(hwnd, kMsgDecoded, key, 0); },
                              [hwnd] { PostMessageW(hwnd, kMsgMeasured, 0, 0); },
                              [hwnd](uint64_t plan) { PostMessageW(hwnd, kMsgOutOfMemory, plan, 0); }});
        Replan();
        Render();
        ShowWindow(hwnd_, SW_SHOW);
    }

    HWND Window() const { return hwnd_; }
    Loader& GetLoader() { return *loader_; }
    const std::vector<FolderInfo>& Info() const { return info_; }
    uint64_t Budget() const { return budget_; }
    const char* Driver() const { return driver_; }
    // kMsgSync で同期した後だけ、計測スレッドから触る。
    std::vector<Record> records;
    size_t loadingFrames = 0; // 「読み込み中」を描いた回数

private:
    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            PostQuitMessage(0);
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        if (app) {
            try {
                if (app->Handle(message, wParam, lParam)) return 0;
            } catch (const std::bad_alloc&) {
                app->ReduceBudget();
                return 0;
            } catch (const HrError& e) {
                if (IsDeviceLost(e.hr)) {
                    app->LoseGraphics();
                    return 0;
                }
                fprintf(stderr, "ui: %s\n", e.what());
                DestroyWindow(hwnd);
                return 0;
            } catch (const std::exception& e) {
                fprintf(stderr, "ui: %s\n", e.what());
                DestroyWindow(hwnd);
                return 0;
            }
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    bool Handle(UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message) {
        case WM_KEYDOWN: OnKey(wParam, Now()); return true;
        case kMsgKey: OnKey(wParam, lParam); return true;
        case kMsgDecoded:
            bitmaps_.erase(wParam); // 画質や大きさの違う画像に替わったので、転送し直す
            if (wParam == CurrentKey()) Render();
            else if (IsNear(wParam)) PostMessageW(hwnd_, kMsgPreupload, 0, 0);
            return true;
        case kMsgOutOfMemory: if (wParam == planGeneration_) ReduceBudget(); return true;
        case kMsgPreupload: Preupload(); return true;
        case kMsgSync: SetEvent(reinterpret_cast<HANDLE>(lParam)); return true;
        case kMsgSample: SampleGpu(*reinterpret_cast<GpuUsage*>(lParam)); return true;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd_, &ps);
            EndPaint(hwnd_, &ps);
            if (loader_) Render();
            return true;
        }
        case kMsgMeasured: SetTimer(hwnd_, kMeasureTimer, 100, nullptr); return true;
        case WM_TIMER:
            if (wParam == kRestoreTimer) RestoreGraphics();
            if (wParam == kMeasureTimer) ApplyMeasured();
            if (wParam == kSettleTimer) {
                KillTimer(hwnd_, kSettleTimer);
                position_.settled = true;
                Replan();
            }
            return true;
        case WM_ERASEBKGND: return true;
        case WM_SIZE:
            if (loader_ && wParam != SIZE_MINIMIZED) Resize();
            return true;
        case WM_DPICHANGED: {
            const auto* r = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return true;
        }
        default: return false;
        }
    }

    void CreateWindows()
    {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"ImageViewerPrototype";
        if (!RegisterClassExW(&wc)) Check(HRESULT_FROM_WIN32(GetLastError()), "RegisterClassExW");
        // 計測時は、表示領域を指定の画素数ちょうどにする。
        const DWORD style = options_.bench ? WS_POPUP : WS_OVERLAPPEDWINDOW;
        hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"ImageViewer prototype", style, options_.bench ? 0 : CW_USEDEFAULT,
                                options_.bench ? 0 : CW_USEDEFAULT, static_cast<int>(options_.width),
                                static_cast<int>(options_.height), nullptr, nullptr, wc.hInstance, this);
        if (!hwnd_) Check(HRESULT_FROM_WIN32(GetLastError()), "CreateWindowExW");
        ReadClientSize();
    }

    void ReadClientSize()
    {
        RECT r{};
        GetClientRect(hwnd_, &r);
        width_ = std::max<LONG>(1, r.right);
        height_ = std::max<LONG>(1, r.bottom);
    }

    void CreateGraphics()
    {
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                       ARRAYSIZE(levels), D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
        driver_ = "hardware";
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
            driver_ = "warp";
        }
        Check(hr, "D3D11CreateDevice");

        ComPtr<IDXGIDevice1> dxgi;
        Check(d3d_.As(&dxgi), "IDXGIDevice1");
        Check(dxgi->SetMaximumFrameLatency(1), "SetMaximumFrameLatency");
        ComPtr<IDXGIAdapter> adapter;
        Check(dxgi->GetAdapter(&adapter), "GetAdapter");
        DXGI_ADAPTER_DESC adapterDesc{};
        Check(adapter->GetDesc(&adapterDesc), "GetDesc");
        printf("adapter: %ls\n", adapterDesc.Description);
        adapter.As(&adapter3_); // なければ GPU メモリの記録を省く
        ComPtr<IDXGIFactory2> factory;
        Check(adapter->GetParent(IID_PPV_ARGS(&factory)), "GetParent");

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.Scaling = DXGI_SCALING_NONE;
        Check(factory->CreateSwapChainForHwnd(d3d_.Get(), hwnd_, &desc, nullptr, nullptr, &swapChain_), "CreateSwapChainForHwnd");

        ComPtr<ID2D1Factory1> d2dFactory;
        Check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2dFactory)), "D2D1CreateFactory");
        ComPtr<ID2D1Device> device;
        Check(d2dFactory->CreateDevice(dxgi.Get(), &device), "CreateDevice");
        Check(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context_), "CreateDeviceContext");
        Check(context_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_), "CreateSolidColorBrush");

        ComPtr<IDWriteFactory> write;
        Check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &write), "DWriteCreateFactory");
        const float fontSize = 24.0f * GetDpiForWindow(hwnd_) / 96.0f;
        Check(write->CreateTextFormat(L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                      DWRITE_FONT_STRETCH_NORMAL, fontSize, L"ja-jp", &text_), "CreateTextFormat");
        Check(text_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER), "SetTextAlignment");
        Check(text_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), "SetParagraphAlignment");
        AttachBackBuffer();
    }

    static bool IsDeviceLost(HRESULT hr)
    {
        return hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
               hr == DXGI_ERROR_DEVICE_HUNG;
    }

    void ReleaseGraphics()
    {
        bitmaps_.clear();
        if (context_) context_->SetTarget(nullptr);
        text_.Reset();
        brush_.Reset();
        context_.Reset();
        swapChain_.Reset();
        adapter3_.Reset();
        if (d3d_) {
            // 同じウィンドウに作り直す前に、古いスワップチェーンを確実に手放す。
            ComPtr<ID3D11DeviceContext> immediate;
            d3d_->GetImmediateContext(&immediate);
            immediate->ClearState();
            immediate->Flush();
        }
        d3d_.Reset();
    }

    void LoseGraphics()
    {
        printf("graphics device lost\n");
        ReleaseGraphics();
        restoreAttempts_ = 0;
        SetTimer(hwnd_, kRestoreTimer, 50, nullptr);
    }

    void RestoreGraphics()
    {
        try {
            CreateGraphics();
        } catch (const std::exception& e) {
            ReleaseGraphics();
            if (++restoreAttempts_ < 100) return; // 次のタイマーで再試行する
            KillTimer(hwnd_, kRestoreTimer);
            throw std::runtime_error(std::string("cannot restore graphics: ") + e.what());
        }
        KillTimer(hwnd_, kRestoreTimer);
        printf("graphics device restored\n");
        Replan();
        Render();
    }

    void AttachBackBuffer()
    {
        ComPtr<IDXGISurface> surface;
        Check(swapChain_->GetBuffer(0, IID_PPV_ARGS(&surface)), "GetBuffer");
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        ComPtr<ID2D1Bitmap1> target;
        Check(context_->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &target), "CreateBitmapFromDxgiSurface");
        context_->SetTarget(target.Get());
    }

    void Resize()
    {
        ReadClientSize();
        if (!context_) return; // 復旧時に新しい大きさで作られる
        context_->SetTarget(nullptr);
        bitmaps_.clear();
        Check(swapChain_->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0), "ResizeBuffers");
        AttachBackBuffer();
        for (uint32_t f = 0; f < native_.size(); ++f)
            for (uint32_t p = 0; p < native_[f].size(); ++p) UpdateCost(f, p);
        Replan();
        Render();
    }

    uint64_t CurrentKey() const { return MakeKey(position_.folder, position_.page); }
    uint32_t PageCount(uint32_t folder) const { return static_cast<uint32_t>(info_[folder].rawBytes.size()); }

    // GPU へ転送しておく対象: 表示中と前後 2 枚、上下のフォルダーの代表画像
    std::vector<uint64_t> NearKeys() const
    {
        std::vector<uint64_t> keys{CurrentKey()};
        for (const int d : {position_.direction, -position_.direction, 2 * position_.direction, -2 * position_.direction}) {
            const int64_t page = int64_t{position_.page} + d;
            if (page >= 0 && page < PageCount(position_.folder)) keys.push_back(MakeKey(position_.folder, static_cast<uint32_t>(page)));
        }
        if (position_.folder + 1 < info_.size()) keys.push_back(MakeKey(position_.folder + 1, info_[position_.folder + 1].representative));
        if (position_.folder > 0) keys.push_back(MakeKey(position_.folder - 1, info_[position_.folder - 1].representative));
        return keys;
    }

    bool IsNear(uint64_t key) const
    {
        const auto keys = NearKeys();
        return std::find(keys.begin(), keys.end(), key) != keys.end();
    }

    void OnKey(WPARAM vk, int64_t inputTime)
    {
        Position next = position_;
        switch (vk) {
        case VK_RIGHT: if (next.page + 1 >= PageCount(next.folder)) return; ++next.page; next.direction = 1; break;
        case VK_LEFT: if (next.page == 0) return; --next.page; next.direction = -1; break;
        case VK_HOME: next.page = 0; next.direction = 1; break;
        case VK_END: next.page = PageCount(next.folder) - 1; next.direction = -1; break;
        case VK_DOWN: if (next.folder + 1 >= info_.size()) return; ++next.folder; break;
        case VK_UP: if (next.folder == 0) return; --next.folder; break;
        case VK_ESCAPE: DestroyWindow(hwnd_); return;
        default: return;
        }
        if (next.folder != position_.folder) {
            info_[position_.folder].representative = position_.page; // 最後に見たページ
            next.page = info_[next.folder].representative;
            next.direction = 1;
        }
        position_ = next;
        position_.settled = false;
        records.push_back({position_.folder, position_.page, false, 0, -1});
        inputs_.push_back(inputTime);
        imageShown_ = false;
        // 次の入力が既に届いていれば、まとめて 1 回だけ描く。
        MSG waiting;
        if (PeekMessageW(&waiting, hwnd_, kMsgKey, kMsgKey, PM_NOREMOVE) || PeekMessageW(&waiting, hwnd_, WM_KEYDOWN, WM_KEYDOWN, PM_NOREMOVE)) {
            records.back().merged = true;
            return;
        }
        inputTime_ = inputTime;
        // 描画を命令し、画面の更新を待つ前に、計画を立て直す。
        Render(true);
        const int64_t now = Now();
        const size_t first = records.size() - inputs_.size();
        for (size_t i = 0; i < inputs_.size(); ++i) records[first + i].latencyMs = ToMs(now - inputs_[i]);
        inputs_.clear();
        records.back().hit = imageShown_;
        records.back().reduced = reducedShown_;
        SetTimer(hwnd_, kSettleTimer, 200, nullptr);
        PostMessageW(hwnd_, kMsgPreupload, 0, 0);
    }

    void UpdateCost(uint32_t folder, uint32_t page)
    {
        const Extent native = native_[folder][page];
        if (native.width == 0) return;
        const Extent fitted = Fit(native, width_, height_);
        info_[folder].decodedBytes[page] = uint64_t{fitted.width} * fitted.height * 4;
    }

    void ApplyMeasured()
    {
        KillTimer(hwnd_, kMeasureTimer);
        for (const auto& m : loader_->TakeMeasured()) {
            const auto folder = static_cast<uint32_t>(m.key >> 32), page = static_cast<uint32_t>(m.key);
            native_[folder][page] = m.size;
            UpdateCost(folder, page);
        }
        Replan();
    }

    void Replan()
    {
        planGeneration_ = loader_->SetPlan(BuildPlan(info_, position_, uint64_t{width_} * height_ * 4, SplitBudget(budget_)), width_, height_);
    }

    void ReduceBudget()
    {
        budget_ = budget_ / 4 * 3;
        bitmaps_.clear();
        printf("memory pressure: budget reduced to %llu MB\n", budget_ >> 20);
        Replan();
    }

    struct GpuImage {
        ComPtr<ID2D1Bitmap> bitmap;
        uint32_t displayWidth, displayHeight;
        bool reduced;
    };

    const GpuImage* Upload(uint64_t key)
    {
        if (const auto it = bitmaps_.find(key); it != bitmaps_.end()) return &it->second;
        const auto image = loader_->Find(key);
        if (!image) return nullptr;
        ComPtr<ID2D1Bitmap> bitmap;
        const auto properties = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        Check(context_->CreateBitmap(D2D1::SizeU(image->width, image->height), image->pixels.get(), image->width * 4, properties, &bitmap),
              "ID2D1DeviceContext::CreateBitmap");
        return &bitmaps_.emplace(key, GpuImage{std::move(bitmap), image->displayWidth, image->displayHeight, image->reduced}).first->second;
    }

    // 1 回に 1 枚だけ転送し、間に入力を処理できるようにする。
    void Preupload()
    {
        if (!context_) return;
        const auto keys = NearKeys();
        std::erase_if(bitmaps_, [&](const auto& item) { return std::find(keys.begin(), keys.end(), item.first) == keys.end(); });
        for (const uint64_t key : keys) {
            if (bitmaps_.contains(key)) continue;
            if (Upload(key)) {
                PostMessageW(hwnd_, kMsgPreupload, 0, 0);
                return;
            }
        }
    }

    void Render(bool replan = false)
    {
        if (!context_) {
            if (replan) Replan();
            return;
        }
        const GpuImage* image = Upload(CurrentKey());
        context_->BeginDraw();
        context_->Clear(D2D1::ColorF(0.1f, 0.1f, 0.1f));
        if (image) {
            const D2D1_SIZE_U size{image->displayWidth, image->displayHeight};
            reducedShown_ = image->reduced;
            const float x = std::floor((width_ - static_cast<float>(size.width)) / 2);
            const float y = std::floor((height_ - static_cast<float>(size.height)) / 2);
            context_->DrawBitmap(image->bitmap.Get(), D2D1::RectF(x, y, x + size.width, y + size.height), 1.0f,
                                 D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            const std::wstring message = loader_->Failed(CurrentKey()) ? L"画像を開けません" : L"読み込み中…";
            context_->DrawTextW(message.c_str(), static_cast<UINT32>(message.size()), text_.Get(),
                                D2D1::RectF(0, 0, static_cast<float>(width_), static_cast<float>(height_)), brush_.Get());
        }
        const bool drawn = image != nullptr;
        if (!drawn) ++loadingFrames;
        Check(context_->EndDraw(), "EndDraw");
        if (replan) Replan();
        Check(swapChain_->Present(options_.sync, 0), "Present");
        if (drawn && !imageShown_) {
            imageShown_ = true;
            if (!records.empty()) records.back().shownMs = ToMs(Now() - inputTime_);
        }
    }

    void SampleGpu(GpuUsage& usage)
    {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (adapter3_ && SUCCEEDED(adapter3_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) usage.bytes = info.CurrentUsage;
    }

    const Options options_;
    std::vector<FolderInfo> info_;
    uint64_t budget_;
    HWND hwnd_ = nullptr;
    uint32_t width_ = 1, height_ = 1;
    Position position_;
    int64_t inputTime_ = 0;
    uint64_t planGeneration_ = 0;
    int restoreAttempts_ = 0;
    bool imageShown_ = false;
    const char* driver_ = "";

    ComPtr<ID3D11Device> d3d_;
    ComPtr<IDXGIAdapter3> adapter3_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID2D1DeviceContext> context_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<IDWriteTextFormat> text_;
    std::map<uint64_t, GpuImage> bitmaps_;
    std::vector<std::vector<Extent>> native_; // 画像の縦横の画素数。0 なら未確認
    std::vector<int64_t> inputs_;             // まとめて描く入力の時刻
    bool reducedShown_ = false;
    std::unique_ptr<Loader> loader_;
};

// ---- 自動計測(別スレッドから入力を送る)----

class Bench {
public:
    Bench(App& app, const Options& options) : app_(app), options_(options), sync_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
        timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))
    {
        if (!sync_ || !timer_) Check(HRESULT_FROM_WIN32(GetLastError()), "CreateEventW/CreateWaitableTimerExW");
        if (!options.csv.empty()) {
            csv_.open(options.csv.c_str());
            if (!csv_) throw std::runtime_error("cannot open csv");
        }
    }

    bool Run()
    {
        printf("driver %s, budget %llu MB, view %ux%u, folders %zu\n", app_.Driver(), app_.Budget() >> 20, options_.width,
               options_.height, app_.Info().size());
        const auto start = Now();
        if (options_.test == L"holdcold") {
            WaitFirstImage();
        } else {
            const bool idle = WaitIdle(10);
            printf("preload %s in %.0f ms\n", idle ? "finished" : "TIMED OUT", ToMs(Now() - start));
            if (!idle) {
                app_.GetLoader().Dump();
                std::this_thread::sleep_for(std::chrono::milliseconds(500)); // 0.5 秒後と比べ、進んでいるかを見る
                app_.GetLoader().Dump();
                return false;
            }
        }
        Sync();
        app_.records.clear();
        app_.loadingFrames = 0;
        PrintMemory("after preload");

        const uint32_t pages = static_cast<uint32_t>(app_.Info()[0].rawBytes.size());
        const uint32_t folders = static_cast<uint32_t>(app_.Info().size());
        if (options_.test == L"flip") {
            Send(VK_RIGHT, std::min(210u, pages - 1), 50);
            return Report("flip", 10);
        }
        if (options_.test == L"hold" || options_.test == L"holdcold") {
            const auto before = app_.GetLoader().Stats();
            Send(VK_RIGHT, options_.count ? std::min(options_.count, pages - 1) : pages - 1, options_.intervalMs);
            const auto after = app_.GetLoader().Stats();
            printf("decodes %llu, discarded %llu\n", after.decodes - before.decodes, after.discarded - before.discarded);
            // 止まってから本来の画質に戻るまで待つ(200ms で止まったと見なす)。
            Pause(400);
            const bool restored = WaitIdle(10);
            const auto last = app_.GetLoader().Find(MakeKey(app_.records.back().folder, app_.records.back().page));
            printf("after stop: %s quality%s\n", last && !last->reduced ? "full" : "REDUCED", restored ? "" : " (not idle)");
            return Report(options_.test == L"hold" ? "hold" : "holdcold", 0);
        }
        if (options_.test == L"folders") {
            for (int i = 0; i < 3; ++i) {
                Send(VK_DOWN, folders - 1, 50);
                Send(VK_UP, folders - 1, 50);
            }
            return Report("folders", 0);
        }
        if (options_.test == L"jump") {
            // 展開済みの範囲の外へ飛ぶ。毎回、先読みが落ち着いてから入力する。
            for (int i = 0; i < 30; ++i) {
                Send(i % 2 ? VK_HOME : VK_END, 1, 0);
                if (!WaitIdle(60)) return false;
                Sync();
            }
            return Report("jump", 0);
        }
        if (options_.test == L"soak") return Soak(folders);
        return false;
    }

private:
    bool WaitIdle(int seconds)
    {
        for (int i = 0; i < seconds; ++i) {
            if (app_.GetLoader().WaitIdle(std::chrono::seconds(1))) return true;
            if (!IsWindow(app_.Window())) throw std::runtime_error("window closed");
        }
        return false;
    }

    void WaitFirstImage()
    {
        while (!app_.GetLoader().Find(0) && !app_.GetLoader().Failed(0)) Pause(1);
    }

    void Pause(double ms)
    {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<int64_t>(ms * 10000);
        if (!SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) Check(HRESULT_FROM_WIN32(GetLastError()), "SetWaitableTimer");
        WaitForSingleObject(timer_.get(), INFINITE);
    }

    // 一定の間隔で入力を送る。前の描画を待たないので、遅れは計測値に現れる。
    void Send(WPARAM key, uint32_t count, double intervalMs)
    {
        const int64_t start = Now();
        for (uint32_t i = 0; i < count; ++i) {
            const double wait = i * intervalMs - ToMs(Now() - start);
            if (wait > 0.1) Pause(wait);
            if (!PostMessageW(app_.Window(), kMsgKey, key, Now())) Check(HRESULT_FROM_WIN32(GetLastError()), "PostMessageW");
        }
        Sync();
    }

    void Sync()
    {
        if (!PostMessageW(app_.Window(), kMsgSync, 0, reinterpret_cast<LPARAM>(sync_.get()))) Check(HRESULT_FROM_WIN32(GetLastError()), "PostMessageW");
        // ウィンドウが閉じられたら待ち続けない。
        while (WaitForSingleObject(sync_.get(), 1000) == WAIT_TIMEOUT)
            if (!IsWindow(app_.Window())) throw std::runtime_error("window closed");
    }

    struct Memory { double privateMb, decodedMb, rawMb, gpuMb; DWORD gdi, user, handles; uint64_t outOfMemory; };

    Memory Sample()
    {
        PROCESS_MEMORY_COUNTERS_EX counters{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters);
        GpuUsage gpu;
        SendMessageW(app_.Window(), kMsgSample, 0, reinterpret_cast<LPARAM>(&gpu));
        const auto stats = app_.GetLoader().Stats();
        DWORD handles = 0;
        GetProcessHandleCount(GetCurrentProcess(), &handles);
        constexpr double mb = 1 << 20;
        return {counters.PrivateUsage / mb, stats.decodedBytes / mb, stats.rawBytes / mb, gpu.bytes / mb,
                GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS), handles,
                stats.outOfMemory};
    }

    void PrintMemory(const char* label)
    {
        const Memory m = Sample();
        printf("%s: private %.0f MB (decoded %.0f, raw %.0f, other %.0f), gpu %.0f MB, gdi %lu, user %lu, handles %lu, oom %llu\n",
               label, m.privateMb, m.decodedMb, m.rawMb, m.privateMb - m.decodedMb - m.rawMb, m.gpuMb, m.gdi, m.user, m.handles,
               m.outOfMemory);
    }

    bool Report(const char* name, size_t warmup)
    {
        PrintMemory("after test");
        std::vector<double> latency, shown;
        size_t misses = 0, never = 0, merged = 0, reduced = 0;
        if (csv_) csv_ << "index,folder,page,hit,latency_ms,shown_ms\n";
        for (size_t i = 0; i < app_.records.size(); ++i) {
            const Record& r = app_.records[i];
            if (csv_) csv_ << i << ',' << r.folder << ',' << r.page << ',' << r.hit << ',' << r.latencyMs << ',' << r.shownMs << '\n';
            if (i < warmup) continue;
            latency.push_back(r.latencyMs);
            if (r.merged) {
                ++merged;
                continue;
            }
            if (!r.hit) ++misses;
            if (r.reduced) ++reduced;
            if (r.shownMs < 0) ++never; else shown.push_back(r.shownMs);
        }
        printf("%s: n=%zu latency median %.1f p95 %.1f max %.1f ms | image shown p95 %.1f max %.1f ms | loading shown %zu, skipped %zu, merged %zu, reduced %zu, failures %llu\n",
               name, latency.size(), Percentile(latency, 50), Percentile(latency, 95), Percentile(latency, 100), Percentile(shown, 95),
               Percentile(shown, 100), misses, never, merged, reduced, app_.GetLoader().Stats().failures);
        return true;
    }

    bool Soak(uint32_t folders)
    {
        if (csv_) csv_ << "cycle,private_mb,decoded_mb,raw_mb,gpu_mb,gdi,user,handles,oom\n";
        for (int cycle = 1; cycle <= options_.cycles; ++cycle) {
            const bool down = cycle % 2 == 1;
            for (uint32_t i = 0; i + 1 < folders; ++i) {
                Send(down ? VK_DOWN : VK_UP, 1, 0);
                Send(cycle % 4 < 2 ? VK_RIGHT : VK_LEFT, 1, 0);
                Pause(30);
            }
            if (!WaitIdle(120)) {
                printf("cycle %d: preload TIMED OUT\n", cycle);
                return false;
            }
            app_.records.clear();
            const Memory m = Sample();
            if (csv_) {
                csv_ << cycle << ',' << m.privateMb << ',' << m.decodedMb << ',' << m.rawMb << ',' << m.gpuMb << ',' << m.gdi << ','
                     << m.user << ',' << m.handles << ',' << m.outOfMemory << '\n';
                csv_.flush();
            }
            if (cycle == 1 || cycle % 10 == 0) PrintMemory(("cycle " + std::to_string(cycle)).c_str());
        }
        return true;
    }

    App& app_;
    const Options& options_;
    UniqueHandle sync_;
    UniqueHandle timer_;
    std::ofstream csv_;
};

UniqueHandle LimitMemory(uint64_t megabytes)
{
    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    if (!job) Check(HRESULT_FROM_WIN32(GetLastError()), "CreateJobObjectW");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limit.ProcessMemoryLimit = static_cast<SIZE_T>(megabytes << 20);
    if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limit, sizeof limit) ||
        !AssignProcessToJobObject(job.get(), GetCurrentProcess()))
        Check(HRESULT_FROM_WIN32(GetLastError()), "AssignProcessToJobObject");
    return job;
}

bool Parse(int argc, wchar_t** argv, Options& o)
{
    if (argc < 2) return false;
    o.root = argv[1];
    for (int i = 2; i + 1 < argc; i += 2) {
        const std::wstring name = argv[i], value = argv[i + 1];
        if (name == L"--test") { o.test = value; o.bench = value != L"none"; }
        else if (name == L"--csv") o.csv = value;
        else if (name == L"--size") { if (swscanf_s(value.c_str(), L"%ux%u", &o.width, &o.height) != 2) return false; }
        else if (name == L"--budget-mb") o.budgetMb = _wtoi(value.c_str());
        else if (name == L"--job-mb") o.jobMb = _wtoi(value.c_str());
        else if (name == L"--interval") o.intervalMs = _wtof(value.c_str());
        else if (name == L"--count") o.count = _wtoi(value.c_str());
        else if (name == L"--sync") o.sync = _wtoi(value.c_str()) ? 1 : 0;
        else if (name == L"--threads") o.threads = _wtoi(value.c_str());
        else if (name == L"--cycles") o.cycles = _wtoi(value.c_str());
        else return false;
    }
    return argc % 2 == 0 && o.width > 0 && o.height > 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        Options options;
        if (!Parse(argc, argv, options)) {
            fwprintf(stderr, L"usage: proto_viewer <folder> [--test none|flip|hold|holdcold|folders|jump|soak] [--size WxH]\n"
                             L"       [--budget-mb N] [--job-mb N] [--cycles N] [--threads N] [--interval ms] [--count N] [--sync 0|1] [--csv file]\n");
            return 2;
        }
        UniqueHandle job;
        if (options.jobMb) job = LimitMemory(options.jobMb);
        ComInit com;
        auto folders = EnumerateFolders(options.root);
        if (folders.empty()) throw std::runtime_error("no images");

        App app(options, std::move(folders));
        std::atomic<bool> ok{true};
        std::thread bench;
        if (options.bench) {
            bench = std::thread([&] {
                try {
                    ok = Bench(app, options).Run();
                } catch (const std::exception& e) {
                    fprintf(stderr, "bench: %s\n", e.what());
                    ok = false;
                }
                PostMessageW(app.Window(), WM_CLOSE, 0, 0);
            });
        }
        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (bench.joinable()) bench.join();
        return ok ? 0 : 1;
    } catch (const std::exception& e) {
        fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
