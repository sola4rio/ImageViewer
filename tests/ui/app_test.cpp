#include "app_driver.h"
#include "sample_image.h"
#include "temp_folder.h"
#include "test.h"
#include "ui/main_window.h"

#include <cstdlib>
#include <functional>
#include <new>

// 確保の失敗を再現する。0 になった確保を1回だけ失敗させる。負なら何もしない。
// 16 バイト以下は除く。Debug の標準ライブラリが、例外を出せない場所で使うため。
static thread_local int g_allocationsUntilFailure = -1;

void* operator new(size_t size)
{
    if (size > 16 && g_allocationsUntilFailure >= 0 && g_allocationsUntilFailure-- == 0) throw std::bad_alloc();
    if (void* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, size_t) noexcept { std::free(memory); }

using namespace iv::test;

namespace {

void FillFolder(const TempFolder& folder)
{
    folder.Write(L"1.jpg", MakeJpeg(3000, 2000));
    folder.Write(L"2.png", MakeSample(GUID_ContainerFormatPng, 300, 200));
    folder.Write(L"10.jpg", MakeJpeg(2000, 3000));
}

RECT WindowRect(HWND window)
{
    RECT r{};
    GetWindowRect(window, &r);
    return r;
}

} // namespace

TEST(OpenFlipAndClose)
{
    const TempFolder folder;
    FillFolder(folder);
    const App app(IV_APP_PATH);
    CHECK(app.ViewText().find(L"ドラッグ") != std::wstring::npos);
    CHECK_EQ(app.PageText().size(), 0u);

    app.Drop(folder.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
    CHECK(app.PageText() == L"1/3");
    app.Key(VK_RIGHT);
    CHECK(WaitUntil([&] { return app.ViewText() == L"2.png"; }));
    CHECK(app.PageText() == L"2/3");
    app.Key(VK_END);
    CHECK(WaitUntil([&] { return app.ViewText() == L"10.jpg"; }));
    app.Key(VK_RIGHT); // 端では止まる
    app.Key(VK_LEFT);
    CHECK(WaitUntil([&] { return app.ViewText() == L"2.png"; }));
    app.Key(VK_HOME);
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
    CHECK_EQ(app.Close(), 0);
}

TEST(ButtonsWorkThroughAutomation)
{
    const TempFolder folder;
    FillFolder(folder);
    const App app(IV_APP_PATH);
    const Automation automation;
    for (const wchar_t* name : {L"開く", L"前へ", L"次へ", L"全画面"}) CHECK(automation.Find(app.Bar(), name));
    CHECK(!automation.IsEnabled(app.Bar(), L"次へ"));

    app.Drop(folder.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
    CHECK(!automation.IsEnabled(app.Bar(), L"前へ"));
    CHECK(automation.IsEnabled(app.Bar(), L"次へ"));
    CHECK(automation.Press(app.Bar(), L"次へ"));
    CHECK(WaitUntil([&] { return app.ViewText() == L"2.png"; }));
    CHECK(automation.Press(app.Bar(), L"前へ"));
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));

    CHECK(automation.Press(app.Bar(), L"全画面"));
    CHECK(WaitUntil([&] { return (GetWindowLongW(app.Main(), GWL_STYLE) & WS_CAPTION) == 0; }));
    CHECK_EQ(app.Close(), 0);
}

TEST(FullscreenKeys)
{
    const TempFolder folder;
    FillFolder(folder);
    const App app(IV_APP_PATH);
    app.Drop(folder.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
    const RECT before = WindowRect(app.Main());

    MONITORINFO monitor{sizeof monitor};
    GetMonitorInfoW(MonitorFromWindow(app.Main(), MONITOR_DEFAULTTONEAREST), &monitor);
    app.Key(VK_F11);
    CHECK(WaitUntil([&] {
        const RECT view = WindowRect(app.View());
        return EqualRect(&view, &monitor.rcMonitor);
    }));
    app.Key(VK_TAB); // バーを出してフォーカスを移す
    CHECK(WaitUntil([&] { return IsWindowVisible(app.Bar()); }));
    app.Key(VK_ESCAPE);
    CHECK(WaitUntil([&] {
        const RECT now = WindowRect(app.Main());
        return EqualRect(&now, &before);
    }));
    CHECK(IsWindowVisible(app.Bar()));
    CHECK(app.ViewText() == L"1.jpg");
    CHECK_EQ(app.Close(), 0);
}

TEST(FailuresAreShownAndRecoverable)
{
    const TempFolder folder, empty;
    FillFolder(folder);
    folder.Write(L"0.jpg", std::vector<uint8_t>(100));
    const App app(IV_APP_PATH);
    app.Drop(folder.Path().wstring() + L"\\none");
    CHECK(WaitUntil([&] { return app.ViewText().find(L"フォルダーが見つかりません") == 0; }));
    app.Drop(empty.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"表示できる画像がありません"; }));
    app.Drop(folder.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"画像を開けません\n0.jpg"; }));
    app.Key(VK_RIGHT);
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
    CHECK_EQ(app.Close(), 0);
}

namespace {

// 同じプロセスでウィンドウを動かし、内部の状態を確かめる。
struct Local {
    explicit Local(const iv::MainWindow::Options& options = {}) : window(options)
    {
        window.View().SetPaintObserver([this](bool image) { ++(image ? images : texts); });
        ShowWindow(window.Handle(), SW_SHOWNOACTIVATE);
    }
    bool Until(const std::function<bool()>& condition)
    {
        return WaitUntil([&] {
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                if (!window.PreTranslate(message)) DispatchMessageW(&message);
            return condition();
        });
    }
    void Key(WPARAM key) { PostMessageW(window.View().Handle(), WM_KEYDOWN, key, 1); }

    iv::MainWindow window;
    int images = 0, texts = 0;
};

} // namespace

TEST(PreloadedPagesNeverShowLoading)
{
    const TempFolder folder;
    for (int i = 0; i < 30; ++i) folder.Write(std::to_wstring(i) + L".jpg", MakeJpeg(1200, 800));
    Local app;
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Page && app.window.Preload().Idle(); }));
    CHECK(app.Until([&] { return app.images > 0; }));
    app.texts = 0;
    for (size_t page = 1; page < 30; ++page) {
        app.Key(VK_RIGHT);
        CHECK(app.Until([&] { return app.window.State().Position().Index() == page; }));
        CHECK(app.window.State().CurrentScreen() == iv::Screen::Page);
    }
    CHECK_EQ(app.texts, 0);
    CHECK(app.window.Preload().PeakBytes() <= app.window.MemoryLimit());
}

TEST(ZoomShowsDetailAndResets)
{
    const TempFolder folder;
    FillFolder(folder);
    Local app;
    iv::ImageView& view = app.window.View();
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Page; }));
    CHECK(!view.WantedDetail());
    PostMessageW(view.Handle(), WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, 2 * WHEEL_DELTA), 0);
    CHECK(app.Until([&] { return view.ZoomState().Percent() == 200; }));
    CHECK(app.Until([&] { return !view.WantedDetail(); })); // 鮮明な画像に差し替わった
    app.Key(VK_RIGHT);
    CHECK(app.Until([&] { return app.window.State().Position().Index() == 1 && app.window.State().CurrentScreen() == iv::Screen::Page; }));
    CHECK_EQ(view.ZoomState().Percent(), 100);
}

// 不具合: 拡大用の画像が、ページを移るまで GPU に残って積み上がった。使用量にも数えていなかった。
TEST(RepeatedZoomReleasesDetail)
{
    const TempFolder folder;
    FillFolder(folder);
    Local app;
    iv::ImageView& view = app.window.View();
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Page && app.window.Preload().Idle(); }));
    const uint64_t detail = iv::DecodedBytes({3000, 2000}), pages = 3 * iv::DecodedBytes(view.Area());
    for (int i = 0; i < 5; ++i) {
        view.ZoomBy(10);
        CHECK(app.Until([&] { return !view.WantedDetail() && view.UploadedBytes() >= detail; }));
        CHECK(app.window.Preload().UsedBytes() >= 2 * detail); // 手元の分と GPU の分
        view.ZoomBy(-10);
        CHECK(app.Until([&] { return view.UploadedBytes() <= pages; }));
    }
    CHECK(app.Until([&] { return app.window.Preload().UsedBytes() < 2 * detail; }));
}

// 不具合: メモリの枯渇中にキーを押すと、例外がメッセージループへ抜けてアプリが終了した
TEST(AllocationFailureOnInputIsRecovered)
{
    const TempFolder folder;
    FillFolder(folder);
    Local app;
    iv::ImageView& view = app.window.View();
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Page && app.window.Preload().Idle(); }));

    const auto survives = [](int failure, const auto& input) {
        bool escaped = false;
        g_allocationsUntilFailure = failure;
        try {
            input();
        } catch (...) {
            escaped = true;
        }
        const bool failed = g_allocationsUntilFailure < 0;
        g_allocationsUntilFailure = -1;
        CHECK(!escaped);
        return failed;
    };
    int injected = 0;
    for (int i = 0; i < 40; ++i) {
        const size_t target = i % 2 ? 0 : 1;
        injected += survives(i / 2, [&] { app.window.PreTranslate({view.Handle(), WM_KEYDOWN, WPARAM(target ? VK_RIGHT : VK_LEFT), 1}); });
        CHECK(app.Until([&] {
            wchar_t text[20]{};
            GetWindowTextW(view.Handle(), text, 20);
            return app.window.State().Position().Index() == target && app.window.State().CurrentScreen() == iv::Screen::Page &&
                   std::wstring(text) == (target ? L"2.png" : L"1.jpg");
        }));
    }
    for (int i = 0; i < 20; ++i) {
        injected += survives(i, [&] { SendMessageW(view.Handle(), WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, 4 * WHEEL_DELTA), 0); });
        CHECK(app.Until([&] { return view.ZoomState().Percent() == 400 && !view.WantedDetail(); }));
        view.ZoomBy(-10);
    }
    CHECK(injected > 10); // 失敗を実際に起こせている
}

TEST(ResizeRedecodesForNewSize)
{
    const TempFolder folder;
    FillFolder(folder);
    Local app;
    app.window.OpenFolder(folder.Path().wstring());
    const auto sharp = [&] {
        const auto image = app.window.Preload().Find(0);
        return image && image->size == iv::Fit({3000, 2000}, app.window.View().Area());
    };
    CHECK(app.Until(sharp));
    const iv::Size before = app.window.View().Area();
    app.Key(VK_F11);
    CHECK(app.Until([&] { return app.window.View().Area() != before; }));
    CHECK(app.window.State().CurrentScreen() == iv::Screen::Page); // 差し替わるまで、今の画像を見せる
    CHECK(app.Until(sharp));
}

TEST(SmallLimitRestoresQualityWhenSettled)
{
    const TempFolder folder;
    for (int i = 0; i < 20; ++i) folder.Write(std::to_wstring(i) + L".jpg", MakeJpeg(3000, 2000));
    Local app({8 << 20});
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Page; }));
    for (int i = 0; i < 10; ++i) app.Key(VK_RIGHT);
    CHECK(app.Until([&] { return app.window.State().Position().Index() == 10; }));
    CHECK(app.Until([&] {
        const auto image = app.window.Preload().Find(10);
        return image && image->size == iv::Fit({3000, 2000}, app.window.View().Area()) && app.window.Preload().Idle();
    }));
}

TEST(ZoomButtonsWorkThroughAutomation)
{
    const TempFolder folder;
    FillFolder(folder);
    const App app(IV_APP_PATH);
    const Automation automation;
    CHECK(app.ZoomText() == L"100%");
    CHECK(!automation.IsEnabled(app.Bar(), L"拡大"));
    app.Drop(folder.Path().wstring());
    CHECK(WaitUntil([&] { return automation.IsEnabled(app.Bar(), L"拡大"); }));
    CHECK(automation.Press(app.Bar(), L"拡大"));
    CHECK(WaitUntil([&] { return app.ZoomText() == L"150%"; }));
    CHECK(automation.Press(app.Bar(), L"縮小"));
    CHECK(WaitUntil([&] { return app.ZoomText() == L"100%"; }));
    CHECK(WaitUntil([&] { return !automation.IsEnabled(app.Bar(), L"縮小"); }));
    CHECK_EQ(app.Close(), 0);
}

TEST(ViewRecoversFromDeviceLoss)
{
    const TempFolder folder;
    FillFolder(folder);
    iv::MainWindow window;
    int images = 0;
    window.View().SetPaintObserver([&images](bool image) { images += image; });
    ShowWindow(window.Handle(), SW_SHOWNOACTIVATE);
    window.OpenFolder(folder.Path().wstring());
    const auto pump = [] {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    };
    CHECK(WaitUntil([&] { pump(); return images > 0; }));
    window.View().SimulateDeviceLoss();
    CHECK(!window.View().HasDevice());
    images = 0;
    CHECK(WaitUntil([&] { pump(); return images > 0; }));
    CHECK(window.View().HasDevice());
}
