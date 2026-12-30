#include "app_driver.h"
#include "sample_image.h"
#include "temp_folder.h"
#include "test.h"
#include "ui/main_window.h"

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
