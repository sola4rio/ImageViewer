#include "app_driver.h"
#include "core/amount_text.h"
#include "core/copy_index.h"
#include "core/utf8.h"
#include "sample_image.h"
#include "sample_pdf.h"
#include "temp_folder.h"
#include "test.h"
#include "ui/main_window.h"
#include "ui/resource.h"
#include "ui/theme.h"

#include <dbt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <new>
#include <numeric>
#include <thread>
#include <utility>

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
    const TempFolder data;
    const App app(IV_APP_PATH, data);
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
    const TempFolder data;
    const App app(IV_APP_PATH, data);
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
    const TempFolder data;
    const App app(IV_APP_PATH, data);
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

// タスクバーが手前に出て、画像の一部を隠さない
TEST(FullscreenCoversTaskbar)
{
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar || !IsWindowVisible(taskbar)) return; // タスクバーのない環境
    const TempFolder folder;
    FillFolder(folder);
    for (const bool maximized : {false, true}) {
        const TempFolder data;
        const App app(IV_APP_PATH, data);
        app.Drop(folder.Path().wstring());
        CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
        SetForegroundWindow(app.Main());
        if (maximized) {
            ShowWindow(app.Main(), SW_MAXIMIZE);
            CHECK(WaitUntil([&] { return IsZoomed(app.Main()); }));
        }
        const RECT bar = WindowRect(taskbar);
        const POINT middle{(bar.left + bar.right) / 2, (bar.top + bar.bottom) / 2};
        const auto covered = [&] { return GetAncestor(WindowFromPoint(middle), GA_ROOT) == app.Main(); };
        app.Key(VK_F11);
        CHECK(WaitUntil(covered));
        const auto begin = std::chrono::steady_clock::now(); // タスクバーは、少し後から出てくることがある
        CHECK(!WaitUntil([&] { return !covered() || std::chrono::steady_clock::now() - begin > std::chrono::seconds(2); }) || covered());
        app.Key(VK_F11);
        CHECK(WaitUntil([&] { return !covered(); })); // 解除したら、タスクバーを使える
        CHECK_EQ(app.Close(), 0);
    }
}

TEST(FailuresAreShownAndRecoverable)
{
    const TempFolder folder, empty;
    FillFolder(folder);
    folder.Write(L"0.jpg", std::vector<uint8_t>(100));
    const TempFolder data;
    const App app(IV_APP_PATH, data);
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
    // announce でなければ、数秒で消える完了の知らせを出さない。ほかの知らせを調べるテストの邪魔になるため
    explicit Local(const iv::MainWindow::Options& options = {}, bool announce = false) : window(announce ? options : Quiet(options))
    {
        window.View().SetPaintObserver([this](bool image) { ++(image ? images : texts); });
        ShowWindow(window.Handle(), SW_SHOWNOACTIVATE);
    }
    static iv::MainWindow::Options Quiet(iv::MainWindow::Options options)
    {
        options.completedTime = options.troubleTime = std::chrono::milliseconds(0);
        return options;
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
    void Key(WPARAM key) { PostMessageW(window.ListShown() ? window.Tiles().List() : window.View().Handle(), WM_KEYDOWN, key, 1); }
    bool Shows(const std::string& page) const { return !window.ListShown() && window.State().CurrentScreen() == iv::Screen::Page && window.State().PageName() == page; }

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

TEST(TaskbarIsToldAboutFullscreen)
{
    std::vector<bool> told;
    iv::MainWindow::Options options;
    options.markFullscreen = [&told](HWND, bool fullscreen) { told.push_back(fullscreen); };
    Local app(options);
    const HWND window = app.window.Handle();
    const UINT created = RegisterWindowMessageW(L"TaskbarCreated");
    SendMessageW(window, created, 0, 0);
    CHECK(told.empty()); // 全画面でなければ、伝えることがない
    SendMessageW(window, WM_COMMAND, IDC_FULLSCREEN, 0);
    CHECK(told == std::vector{true});
    SendMessageW(window, created, 0, 0); // タスクバーが作り直されたら、伝え直す
    CHECK(told == (std::vector{true, true}));
    SendMessageW(window, WM_COMMAND, IDC_FULLSCREEN, 0);
    CHECK(told == (std::vector{true, true, false}));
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
        const auto image = app.window.FindImage(0);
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
        const auto image = app.window.FindImage(10);
        return image && image->size == iv::Fit({3000, 2000}, app.window.View().Area()) && app.window.Preload().Idle();
    }));
}

TEST(ZoomButtonsWorkThroughAutomation)
{
    const TempFolder folder;
    FillFolder(folder);
    const TempFolder data;
    const App app(IV_APP_PATH, data);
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

namespace {

// 中身の見分けがつくように、フォルダーごとに枚数を変える。
struct Album {
    explicit Album(int folders)
    {
        for (int i = 0; i < folders; ++i) {
            const std::wstring name = std::to_wstring(i + 1);
            std::filesystem::create_directory(root.Path() / name);
            for (int page = 0; page < 3 + i % 3; ++page) root.Write(name + L"\\" + std::to_wstring(page + 1) + L".jpg", MakeJpeg(600, 400));
        }
    }
    std::wstring Path(int number) const { return (root.Path() / std::to_wstring(number)).wstring(); }

    TempFolder root;
};

std::wstring Names(const iv::MainWindow& window)
{
    std::wstring names;
    for (size_t i = 0; i < window.Folders().Count(); ++i) {
        const std::string& path = window.Folders().At(i).path;
        names += std::wstring(path.begin() + static_cast<ptrdiff_t>(path.rfind('\\') + 1), path.end()) + L" ";
    }
    return names;
}

void Drag(iv::FolderTiles& tiles, int from, POINT to, bool release = true)
{
    NMLISTVIEW drag{};
    drag.hdr = {tiles.List(), 0, static_cast<UINT>(LVN_BEGINDRAG)};
    drag.iItem = from;
    SendMessageW(tiles.Handle(), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&drag));
    SendMessageW(tiles.Handle(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(to.x, to.y));
    if (release) SendMessageW(tiles.Handle(), WM_LBUTTONUP, 0, MAKELPARAM(to.x, to.y));
}

} // namespace

TEST(ParentFolderAddsAllAndUpDownMoves)
{
    const Album album(5);
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Folders().Count() == 5; }));
    CHECK(Names(app.window) == L"1 2 3 4 5 ");
    CHECK(app.Until([&] { return app.window.Preload().Idle(); }));
    app.Key(VK_UP); // 端では止まる
    app.Key(VK_RIGHT);
    app.Key(VK_RIGHT);
    app.Key(VK_DOWN);
    CHECK(app.Until([&] { return app.window.State().Position().Count() == 4 && app.Shows("1.jpg"); }));
    app.Key(VK_UP);
    CHECK(app.Until([&] { return app.window.State().Position().Count() == 3 && app.Shows("3.jpg"); })); // 最後に見たページ
    app.window.OpenFolder(album.Path(4) + L"\\"); // 登録済みなら、そこへ移る
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\4") && app.Shows("1.jpg"); }));
    CHECK_EQ(app.window.Folders().Count(), 5u);
}

TEST(PreloadedFoldersNeverShowLoading)
{
    const Album album(12);
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 12 && app.images > 0 && app.window.Settled(); }));
    app.texts = 0;
    for (size_t i = 1; i < 12; ++i) {
        app.Key(VK_DOWN);
        CHECK(app.Until([&] { return app.window.State().Folder() == app.window.Folders().At(i).path; }));
        CHECK(app.window.State().CurrentScreen() == iv::Screen::Page);
    }
    CHECK_EQ(app.texts, 0);
}

TEST(SeveralFoldersAndFailuresKeepOrder)
{
    const Album album(3);
    std::filesystem::create_directory(album.root.Path() / L"empty");
    Local app;
    app.window.OpenFolders({album.root.Path().wstring() + L"\\empty", album.Path(2), album.root.Path().wstring() + L"\\none", album.Path(1), album.Path(2)});
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.Shows("1.jpg"); }));
    CHECK(Names(app.window) == L"2 none 1 ");
    CHECK_EQ(app.window.State().Position().Count(), 4u);
    app.Key(VK_DOWN); // エラーのフォルダーも飛ばさない
    CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Error && app.window.State().Error() == iv::LoadError::NotFound; }));
    std::filesystem::copy(album.Path(3), album.root.Path() / L"none");
    app.Key(VK_DOWN);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\1") && app.Shows("1.jpg"); }));
    app.Key(VK_UP); // 開くたびに確かめるので、復旧していれば表示される
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\none") && app.Shows("1.jpg"); }));
}

TEST(ListShowsTilesAndOpens)
{
    const Album album(20);
    Local app;
    CHECK(app.window.ListShown() && IsWindowVisible(app.window.View().Handle())); // 空なら案内を出す
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 20 && app.Shows("1.jpg"); }));
    for (int i = 0; i < 18; ++i) app.Key(VK_DOWN);
    app.Key(VK_RIGHT);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\19") && app.Shows("2.jpg"); }));

    app.window.ShowList();
    iv::FolderTiles& tiles = app.window.Tiles();
    CHECK(IsWindowVisible(tiles.Handle()) && !IsWindowVisible(app.window.View().Handle()));
    CHECK_EQ(tiles.Selected(), 18u);
    iv::ListPosition visible = tiles.Visible();
    CHECK(visible.first <= 18 && visible.first + visible.count > 18); // 見ていたフォルダーまでスクロールする
    const auto pictures = [&] {
        visible = tiles.Visible();
        for (size_t i = visible.first; i < visible.first + visible.count; ++i)
            if (!app.window.FindThumbnail(i)) return false;
        return visible.count > 0;
    };
    CHECK(app.Until(pictures));

    app.Key(VK_HOME);
    CHECK(app.Until([&] { return tiles.Selected() == 0 && tiles.Visible().first == 0; }));
    CHECK(app.Until(pictures));
    RECT client{};
    GetClientRect(tiles.Handle(), &client);
    CHECK_EQ(visible.count, 16u); // 4×4
    app.Key(VK_RIGHT);
    app.Key(VK_DOWN);
    CHECK(app.Until([&] { return tiles.Selected() == 5; }));
    app.Key(VK_RETURN);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\6") && app.Shows("1.jpg"); }));
}

TEST(TilesAreReordered)
{
    const Album album(6);
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 6 && app.Shows("1.jpg"); }));
    app.window.ShowList();
    iv::FolderTiles& tiles = app.window.Tiles();
    RECT client{};
    GetClientRect(tiles.Handle(), &client);
    const int width = client.right / 4, height = client.bottom / 4;
    Drag(tiles, 0, {2 * width + width / 4, height / 2}); // 3番目の左側へ
    CHECK(Names(app.window) == L"2 1 3 4 5 6 ");
    CHECK_EQ(tiles.Selected(), 1u);
    Drag(tiles, 0, {width, 3 * height}); // 余白なら末尾へ
    CHECK(Names(app.window) == L"1 3 4 5 6 2 ");
    Drag(tiles, 0, {client.right + 50, height}); // 外で離したら取り消す
    CHECK(Names(app.window) == L"1 3 4 5 6 2 ");
    Drag(tiles, 0, {3 * width, height / 2}, false);
    app.Key(VK_ESCAPE);
    app.Until([&] { return GetCapture() != tiles.Handle(); });
    SendMessageW(tiles.Handle(), WM_LBUTTONUP, 0, MAKELPARAM(3 * width, height / 2));
    CHECK(Names(app.window) == L"1 3 4 5 6 2 ");

    const auto alt = [&](WPARAM key) { app.window.PreTranslate({tiles.List(), WM_SYSKEYDOWN, key, 1 << 29}); };
    app.Key(VK_HOME);
    CHECK(app.Until([&] { return tiles.Selected() == 0; }));
    alt(VK_RIGHT);
    CHECK(Names(app.window) == L"3 1 4 5 6 2 ");
    alt(VK_DOWN);
    CHECK(Names(app.window) == L"3 4 5 6 2 1 ");
    alt(VK_UP);
    alt(VK_LEFT);
    CHECK(Names(app.window) == L"1 3 4 5 6 2 ");

    app.Key(VK_DELETE); // 一覧から外すだけで、元のフォルダーは残る
    CHECK(app.Until([&] { return app.window.Folders().Count() == 5; }));
    CHECK(Names(app.window) == L"3 4 5 6 2 " && tiles.Selected() == 0 && std::filesystem::exists(album.Path(1) + L"\\1.jpg"));
    for (int i = 0; i < 5; ++i) app.Key(VK_DELETE);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 0 && IsWindowVisible(app.window.View().Handle()); }));
    CHECK(app.Until([&] { return app.window.Preload().UsedBytes() == 0; }));
}

TEST(RemovedFolderStartsFromFirstPage)
{
    const Album album(2);
    Local app;
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    app.Key(VK_END);
    CHECK(app.Until([&] { return app.Shows("3.jpg"); }));
    app.window.RemoveFolder(0);
    CHECK(app.window.State().CurrentScreen() == iv::Screen::Welcome);
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
}

TEST(FoldersAreRestoredAfterRestart)
{
    const TempFolder data;
    const Album album(4);
    const Automation automation;
    {
        const App app(IV_APP_PATH, data);
        app.Drop({album.Path(3), album.Path(1), album.Path(2)});
        CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg" && app.PageText() == L"1/3"; }));
        app.Key(VK_DOWN);
        app.Key(VK_RIGHT);
        CHECK(WaitUntil([&] { return app.ViewText() == L"2.jpg" && app.PageText() == L"2/4"; }));
        CHECK_EQ(app.Close(), 0);
    }
    std::filesystem::rename(album.Path(3), album.Path(9)); // 1つは、使えなくなっている
    {
        const App app(IV_APP_PATH, data);
        CHECK(WaitUntil([&] { return app.ListShown() && ListView_GetItemCount(app.Tiles()) == 3; }));
        CHECK(WaitUntil([&] { return automation.Find(app.Tiles(), L"1") != nullptr; })); // 画像ができると、状態の文が消える
        CHECK(WaitUntil([&] { return automation.Find(app.Tiles(), L"3 (フォルダーが見つかりません。移動または削除された可能性があります)") != nullptr; }));
        app.Key(VK_RETURN); // 前回見ていたフォルダーが選ばれている
        CHECK(WaitUntil([&] { return app.ViewText() == L"2.jpg" && app.PageText() == L"2/4"; }));
        CHECK(automation.Press(app.Bar(), L"一覧"));
        CHECK(WaitUntil([&] { return app.ListShown() && !automation.IsEnabled(app.Bar(), L"一覧"); }));
        CHECK_EQ(app.Close(), 0);
    }
}

TEST(PositionSurvivesForcedExit)
{
    const TempFolder data;
    const Album album(1);
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    Local app(options);
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    app.Key(VK_END);
    CHECK(app.Until([&] { // 終了の処理をしなくても、書かれている
        std::ifstream file(data.Path() / L"folders.txt", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {}).find("\t3.jpg\n") != std::string::npos;
    }));
}

TEST(SecondLaunchActivatesFirst)
{
    const TempFolder data;
    const App first(IV_APP_PATH, data);
    ShowWindow(first.Main(), SW_MINIMIZE);
    CHECK(WaitUntil([&] { return IsIconic(first.Main()); }));
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION process{};
    std::wstring command = L"\"" + std::wstring(IV_APP_PATH) + L"\" --data-folder \"" + data.Path().wstring() + L"\"";
    CHECK(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process));
    const iv::UniqueHandle second(process.hProcess), thread(process.hThread);
    CHECK_EQ(WaitForSingleObject(second.Get(), 10000), WAIT_OBJECT_0);
    CHECK(WaitUntil([&] { return !IsIconic(first.Main()); }));
    const TempFolder other;
    const App separate(IV_APP_PATH, other); // 保存する場所が違えば、別に動く
    CHECK_EQ(separate.Close(), 0);
    CHECK_EQ(first.Close(), 0);
}

TEST(AllocationFailureInListIsRecovered)
{
    const Album album(6);
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 6 && app.window.Preload().Idle(); }));
    int injected = 0;
    for (int i = 0; i < 60; ++i) {
        const bool list = !app.window.ListShown();
        g_allocationsUntilFailure = i / 2;
        if (list) SendMessageW(app.window.Handle(), WM_COMMAND, IDC_LIST, 0);
        else SendMessageW(app.window.Tiles().List(), WM_KEYDOWN, VK_RETURN, 0);
        injected += g_allocationsUntilFailure < 0;
        g_allocationsUntilFailure = -1;
        CHECK(app.Until([&] {
            if (app.window.ListShown() != list) { // 途中で止まったら、もう一度押せば進む
                if (list) SendMessageW(app.window.Handle(), WM_COMMAND, IDC_LIST, 0);
                else SendMessageW(app.window.Tiles().List(), WM_KEYDOWN, VK_RETURN, 0);
            }
            return list ? app.window.ListShown() && IsWindowVisible(app.window.Tiles().Handle()) : app.Shows("1.jpg");
        }));
    }
    CHECK(injected > 5);
}
// 不具合: 末尾までスクロールしても、最下段のフォルダー名が切れた
TEST(LastTileIsFullyVisible)
{
    const Album album(21);
    // 折り返しが必要な長い名前が、先頭と末尾にあってもよい
    const std::wstring longName = L"とても長いフォルダー名の例 2026年12月 現場写真 確認用 最終版 改訂2 とても長いフォルダー名の例 2026年12月";
    std::filesystem::rename(album.Path(1), album.root.Path() / (L"0 " + longName));
    std::filesystem::rename(album.Path(21), album.root.Path() / (L"99 " + longName));
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 21 && app.Shows("1.jpg"); }));
    app.window.ShowList();
    iv::FolderTiles& tiles = app.window.Tiles();
    const auto room = [&](size_t index) {
        RECT client{};
        GetClientRect(tiles.List(), &client);
        return client.bottom - tiles.CellRect(index).bottom;
    };
    for (const int height : {768, 1001, 600}) {
        SetWindowPos(app.window.Handle(), nullptr, 0, 0, 1100, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        app.Key(VK_HOME);
        app.Key(VK_END);
        CHECK(app.Until([&] { return tiles.Selected() == 20; }));
        CHECK(room(20) >= -1 && room(20) <= 4);
    }
    CHECK((GetWindowLongW(tiles.List(), GWL_STYLE) & WS_HSCROLL) == 0);
    while (app.window.Folders().Count() > 16) app.window.RemoveFolder(1);
    CHECK((GetWindowLongW(tiles.List(), GWL_STYLE) & WS_VSCROLL) == 0); // 16件なら、ちょうど1画面に収まる
    CHECK(room(15) >= -1);
}

// 不具合: 右端の列に長い名前があると、右に余白と横のスクロールバーが出た
TEST(ListNeverScrollsSideways)
{
    const std::wstring longName = L" 現場写真" + std::wstring(120, L'長');
    for (const bool longNames : {false, true}) {
        const Album album(21);
        if (longNames)
            for (int i = 1; i <= 21; ++i) std::filesystem::rename(album.Path(i), album.Path(i) + longName);
        Local app;
        app.window.OpenFolder(album.root.Path().wstring());
        CHECK(app.Until([&] { return app.window.Folders().Count() == 21 && app.Shows("1.jpg"); }));
        app.window.ShowList();
        const HWND list = app.window.Tiles().List();
        const std::wstring name = longNames ? L"4" + longName : L"4"; // 読み上げには、省略しない名前を渡す
        CHECK(app.Until([&] { // 画像ができると、状態の文が消える
            std::wstring spoken(300, L'\0');
            ListView_GetItemText(list, 3, 0, spoken.data(), 300);
            return spoken.c_str() == name;
        }));
        const auto check = [&] {
            app.Until([&] { return !GetUpdateRect(list, nullptr, FALSE); });
            CHECK((GetWindowLongW(list, GWL_STYLE) & WS_HSCROLL) == 0);
            CHECK_EQ(app.window.Tiles().CellRect(0).left, 0L);
        };
        for (const int width : {1100, 1101, 1102, 1103, 1400, 900, 1700, 700, 1100}) {
            SetWindowPos(app.window.Handle(), nullptr, 0, 0, width, 800, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            check();
            app.Key(VK_END);
            check();
            app.Key(VK_HOME);
            check();
        }
        while (app.window.Folders().Count() > 2) {
            app.window.RemoveFolder(app.window.Folders().Count() - 1);
            check();
        }
    }
}

namespace {

// 応答や失敗を差し替えられる保存場所。\\nas\名前 を、一時フォルダーの同じ名前のフォルダーに読み替える。
struct Nas {
    struct State {
        std::filesystem::path root;
        std::atomic<iv::LoadError> folderError = iv::LoadError::None, pageError = iv::LoadError::None;
        std::atomic<bool> folderStuck = false, pageStuck = false;
        std::atomic<int> folderReads = 0;
        HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ~State() { CloseHandle(release); }
        std::wstring Real(const std::wstring& path) const { return path.starts_with(L"\\\\nas\\") ? root.wstring() + path.substr(5) : path; }
        void Answer(const std::wstring& path, std::atomic<bool>& stuck, const std::atomic<iv::LoadError>& error)
        {
            if (!path.starts_with(L"\\\\nas\\")) return;
            if (stuck) WaitForSingleObject(release, 20000);
            if (error != iv::LoadError::None) throw iv::LoadFailure(error, "test");
        }
    };
    explicit Nas(int folders) : album(folders) { state->root = album.root.Path(); }
    ~Nas() { SetEvent(state->release); }

    iv::MainWindow::Options Options() const
    {
        iv::MainWindow::Options options;
        options.readFolder = [s = state](const std::wstring& path, const std::stop_token& stop) {
            ++s->folderReads;
            s->Answer(path, s->folderStuck, s->folderError);
            return iv::ReadFolder(s->Real(path), stop);
        };
        options.pageFunctions.read = [s = state](const std::wstring& path, const std::stop_token& stop) {
            s->Answer(path, s->pageStuck, s->pageError);
            return iv::ReadImageFile(s->Real(path), stop);
        };
        return options;
    }
    std::vector<std::wstring> Paths(int count) const
    {
        std::vector<std::wstring> paths;
        for (int i = 1; i <= count; ++i) paths.push_back(L"\\\\nas\\" + std::to_wstring(i));
        return paths;
    }

    Album album;
    std::shared_ptr<State> state = std::make_shared<State>();
};

HWND NoticeButton(iv::MainWindow& window, int command)
{
    const HWND button = GetDlgItem(window.Notices().Handle(), command);
    return IsWindowVisible(button) ? button : nullptr;
}

std::wstring NoticeLine(iv::MainWindow& window)
{
    const HWND label = FindWindowExW(window.Notices().Handle(), nullptr, L"Static", nullptr);
    wchar_t text[300]{};
    if (IsWindowVisible(label)) GetWindowTextW(label, text, 300);
    return text;
}

std::wstring ViewLine(iv::MainWindow& window)
{
    wchar_t text[300]{};
    GetWindowTextW(window.View().Handle(), text, 300);
    return text;
}

bool HasError(iv::MainWindow& window, iv::LoadError error)
{
    return window.State().CurrentScreen() == iv::Screen::Error && window.State().Error() == error;
}

} // namespace

TEST(ReloadReflectsOnlyChanges)
{
    const Album album(3); // 3番目は5枚
    Local app;
    app.window.OpenFolder(album.Path(3));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Settled(); }));
    app.Key(VK_RIGHT);
    app.Key(VK_RIGHT);
    CHECK(app.Until([&] { return app.Shows("3.jpg"); }));
    app.window.View().ZoomBy(1);
    const auto shown = app.window.FindImage(2);
    app.texts = 0;
    std::filesystem::remove(album.Path(3) + L"\\1.jpg");
    album.root.Write(L"3\\10.jpg", MakeJpeg(600, 400));
    album.root.Write(L"3\\11.jpg", MakeJpeg(600, 400));
    app.Key(VK_F5);
    CHECK(app.Until([&] { return app.window.State().Position().Count() == 6 && app.window.Settled(); }));
    CHECK(app.Shows("3.jpg") && app.window.State().Position().Index() == 1);
    CHECK(app.window.FindImage(1) == shown); // 変わっていないページは、読み直さない
    CHECK(app.texts == 0 && app.window.View().ZoomState().Percent() == 150);

    album.root.Write(L"3\\3.jpg", MakeJpeg(900, 300)); // 表示中のファイルが更新された
    app.Key(VK_F5);
    CHECK(app.Until([&] { return app.window.FindImage(1) && app.window.FindImage(1)->sourceSize == iv::Size{900, 300}; }));
    CHECK(app.Shows("3.jpg") && app.window.View().ZoomState().Percent() == 100);
    std::filesystem::remove(album.Path(3) + L"\\3.jpg");
    app.Key(VK_F5);
    CHECK(app.Until([&] { return app.Shows("4.jpg"); })); // なくなったら、次のページ
    app.Key(VK_F5);
    CHECK(app.Until([&] { return app.window.Settled(); }));
    CHECK(app.Shows("4.jpg"));
}

TEST(UnreachableFolderRecoversByItself)
{
    const Nas nas(1);
    nas.state->folderError = iv::LoadError::Unreachable;
    Local app(nas.Options());
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return HasError(app.window, iv::LoadError::Unreachable) && NoticeButton(app.window, IDC_RELOAD); }));
    CHECK(app.window.Folders().Count() == 1 && !NoticeButton(app.window, IDC_SIGN_IN));
    nas.state->folderError = iv::LoadError::None;
    CHECK(app.Until([&] { return app.Shows("1.jpg"); })); // 2秒後に、操作なしで直る
    CHECK(app.Until([&] { return !app.window.Notices().Visible(); }));
    CHECK_EQ(nas.state->folderReads.load(), 2);
}

TEST(FailedPageRecoversByItself)
{
    const Nas nas(1);
    nas.state->pageError = iv::LoadError::InUse;
    Local app(nas.Options());
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return HasError(app.window, iv::LoadError::InUse); }));
    nas.state->pageError = iv::LoadError::None;
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
}

TEST(ReloadAllChecksDeadServerOnce)
{
    const Nas nas(6);
    Local app(nas.Options());
    app.window.OpenFolders(nas.Paths(6));
    CHECK(app.Until([&] { return app.window.Folders().Count() == 6 && app.Shows("1.jpg") && app.window.Settled(); }));
    app.window.OpenFolder(nas.album.Path(2)); // 別の接続先
    CHECK(app.Until([&] { return app.window.Folders().Count() == 7 && app.window.State().Position().Count() == 4 && app.window.Settled(); }));
    app.Key(VK_UP);
    CHECK(app.Until([&] { return app.window.State().Folder() == "\\\\nas\\6" && app.Shows("1.jpg"); }));
    nas.state->folderError = iv::LoadError::Unreachable;
    nas.state->folderReads = 0;
    app.texts = 0;
    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_RELOAD_ALL, 0);
    CHECK(app.Until([&] { return app.window.Folders().At(5).error == iv::LoadError::Unreachable && app.window.Settled(); }));
    CHECK_EQ(nas.state->folderReads.load(), 2); // 接続先ごとに1回
    CHECK(app.window.Folders().At(6).error == iv::LoadError::None);
    CHECK(app.texts == 0 && app.Shows("1.jpg")); // 前の内容を表示し続ける
    CHECK(NoticeLine(app.window).find(L"保存場所に接続できません") == 0 && NoticeButton(app.window, IDC_RELOAD));

    app.window.ShowList();
    CHECK(app.Until([&] { return app.window.FindThumbnail(0) != nullptr; }));
    CHECK(!app.window.Notices().Visible());
    nas.state->folderError = iv::LoadError::None;
    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_RELOAD_ALL, 0);
    CHECK(app.Until([&] { return app.window.Settled(); }));
    for (size_t i = 0; i < 7; ++i) CHECK(app.window.Folders().At(i).error == iv::LoadError::None);
}

TEST(UnresponsiveFolderCanBeCancelled)
{
    const Nas nas(2);
    nas.state->folderStuck = true;
    iv::MainWindow::Options options = nas.Options();
    options.slowDelay = std::chrono::milliseconds(300);
    Local app(options);
    app.window.OpenFolders(nas.Paths(2));
    CHECK(app.Until([&] { return ViewLine(app.window) == L"読み込み中" && NoticeButton(app.window, IDC_CANCEL_LOADING); }));
    CHECK(app.Until([&] { return ViewLine(app.window).find(L"保存場所から応答がありません") == 0; }));
    const auto begin = std::chrono::steady_clock::now();
    SendMessageW(NoticeButton(app.window, IDC_CANCEL_LOADING), BM_CLICK, 0, 0);
    CHECK(HasError(app.window, iv::LoadError::Cancelled) && std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
    CHECK(app.window.Folders().Count() == 1 && NoticeButton(app.window, IDC_RELOAD));

    app.window.OpenFolder(nas.album.Path(1)); // 応答しない場所があっても、ほかは開ける
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    app.Key(VK_UP);
    CHECK(app.Until([&] { return app.window.State().Folder() == "\\\\nas\\1"; }));
    nas.state->folderStuck = false;
    app.Key(VK_F5);
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
}

TEST(UnresponsivePageCanBeCancelled)
{
    const Nas nas(1);
    nas.state->pageStuck = true;
    iv::MainWindow::Options options = nas.Options();
    options.slowDelay = std::chrono::milliseconds(300);
    Local app(options);
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return ViewLine(app.window) == L"読み込み中"; }));
    CHECK(app.Until([&] { return NoticeButton(app.window, IDC_CANCEL_LOADING) != nullptr; }));
    nas.state->pageStuck = false;
    SendMessageW(NoticeButton(app.window, IDC_CANCEL_LOADING), BM_CLICK, 0, 0);
    CHECK(HasError(app.window, iv::LoadError::Cancelled));
    CHECK(ViewLine(app.window) == L"読み込みを中止しました\n1.jpg");
    app.Key(VK_RIGHT);
    CHECK(app.Until([&] { return app.Shows("2.jpg"); }));
    app.Key(VK_LEFT);
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
}

TEST(SignInReadsFolderAgain)
{
    const Nas nas(2);
    nas.state->folderError = iv::LoadError::Authentication;
    iv::MainWindow::Options options = nas.Options();
    const auto answer = std::make_shared<std::atomic<iv::SignInResult>>(iv::SignInResult::Cancelled);
    const auto asked = std::make_shared<std::atomic<int>>(0);
    options.signIn = [=, s = nas.state](HWND owner, const std::wstring& path) {
        CHECK(IsWindow(owner) && path == L"\\\\nas\\1");
        ++*asked;
        if (*answer == iv::SignInResult::Connected) s->folderError = iv::LoadError::None;
        return answer->load();
    };
    Local app(options);
    app.window.OpenFolders(nas.Paths(2));
    CHECK(app.Until([&] { return HasError(app.window, iv::LoadError::Authentication) && app.window.Folders().Count() == 2 && app.window.Settled(); }));
    const int reads = nas.state->folderReads;
    CHECK(reads <= 2);
    app.Key(VK_DOWN); // 移動するだけでは、試し直さない
    app.Key(VK_UP);
    CHECK(app.Until([&] { return app.window.State().Folder() == "\\\\nas\\1"; }));
    SendMessageW(NoticeButton(app.window, IDC_SIGN_IN), BM_CLICK, 0, 0);
    CHECK(app.Until([&] { return *asked == 1 && IsWindowEnabled(NoticeButton(app.window, IDC_SIGN_IN)); }));
    CHECK(HasError(app.window, iv::LoadError::Authentication));
    CHECK_EQ(nas.state->folderReads.load(), reads); // 取り消したら、何もしない
    app.window.ShowList(); // 一覧からもサインインできる
    CHECK(NoticeLine(app.window) == L"保存場所にサインインできません");
    *answer = iv::SignInResult::Connected;
    SendMessageW(NoticeButton(app.window, IDC_SIGN_IN), BM_CLICK, 0, 0);
    CHECK(app.Until([&] { return app.window.FindThumbnail(0) && app.window.FindThumbnail(1); }));
    CHECK(app.Until([&] { return !app.window.Notices().Visible(); }));
}

namespace {

double Light(COLORREF color)
{
    const auto linear = [](BYTE value) { return std::pow(value / 255.0, 2.2); };
    return 0.2126 * linear(GetRValue(color)) + 0.7152 * linear(GetGValue(color)) + 0.0722 * linear(GetBValue(color)) + 0.05;
}

// 背景との明暗の比が3以上ある枠が、ボタンの四方を囲む太さ。一番細い辺の値を返す
int FocusRing(HWND notice, HWND button)
{
    RECT client{}, area{};
    GetClientRect(notice, &client);
    GetWindowRect(button, &area);
    MapWindowPoints(nullptr, notice, reinterpret_cast<POINT*>(&area), 2);
    const HDC screen = GetDC(nullptr);
    const iv::UniqueMemoryDc dc(CreateCompatibleDC(screen));
    const iv::UniqueBitmap bitmap(CreateCompatibleBitmap(screen, client.right, client.bottom));
    ReleaseDC(nullptr, screen);
    const HGDIOBJ previous = SelectObject(dc.Get(), bitmap.Get());
    SendMessageW(notice, WM_ERASEBKGND, reinterpret_cast<WPARAM>(dc.Get()), 0);
    const auto light = [&](LONG x, LONG y) { return Light(GetPixel(dc.Get(), x, y)); };
    const double background = light(0, 0);
    const auto thickness = [&](LONG x, LONG y, LONG dx, LONG dy) {
        int count = 0;
        for (; x >= 0 && y >= 0 && x < client.right && y < client.bottom; x += dx, y += dy) {
            const double value = light(x, y);
            if (std::max(value, background) / std::min(value, background) >= 3) ++count;
            else if (count > 0) break;
        }
        return count;
    };
    const LONG x = (area.left + area.right) / 2, y = (area.top + area.bottom) / 2;
    const int result = std::min({thickness(area.left - 1, y, -1, 0), thickness(area.right, y, 1, 0), thickness(x, area.top - 1, 0, -1), thickness(x, area.bottom, 0, 1)});
    SelectObject(dc.Get(), previous);
    return result;
}
int FocusRing(iv::MainWindow& window, HWND button) { return FocusRing(window.Notices().Handle(), button); }

} // namespace

TEST(FocusedNoticeButtonHasThickFrame)
{
    const Nas nas(1);
    nas.state->folderError = iv::LoadError::Authentication;
    Local app(nas.Options());
    app.window.OpenFolders(nas.Paths(1));
    for (const bool centered : {true, false}) { // 暗い背景の中央と、明るい帯
        if (!centered) app.window.ShowList();
        CHECK(app.Until([&] { return NoticeButton(app.window, IDC_SIGN_IN) && app.window.Settled() && app.window.Notices().Centered() == centered; }));
        std::vector<HWND> buttons{NoticeButton(app.window, IDC_SIGN_IN)};
        if (centered) buttons.insert(buttons.begin(), NoticeButton(app.window, IDC_RELOAD)); // 一覧では、サインインだけが出る
        const int thick = iv::ScaleForDpi(3, GetDpiForWindow(app.window.Handle()));
        const int reads = nas.state->folderReads;
        for (const HWND button : buttons) CHECK_EQ(FocusRing(app.window, button), 0);
        for (const HWND button : buttons) {
            app.Key(VK_TAB);
            CHECK(app.Until([&] { return GetFocus() == button; }));
            CHECK(FocusRing(app.window, button) >= thick);
        }
        app.Key(VK_ESCAPE);
        CHECK(app.Until([&] { return !app.window.Notices().HasFocus(); }));
        for (const HWND button : buttons) CHECK_EQ(FocusRing(app.window, button), 0);
        CHECK_EQ(nas.state->folderReads.load(), reads); // 選ぶだけでは、実行しない
    }
}
TEST(FocusedBarButtonHasThickFrame)
{
    const TempFolder folder;
    FillFolder(folder);
    Local app;
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Page && app.window.Settled(); }));
    const HWND bar = FindWindowExW(app.window.Handle(), nullptr, L"ImageViewerBar", nullptr), toolbar = FindWindowExW(bar, nullptr, TOOLBARCLASSNAMEW, nullptr);
    const int thick = iv::ScaleForDpi(3, GetDpiForWindow(bar));
    // ボタンの内側の縁に沿って、背景との明暗の比が3以上ある太さ。一番細い辺の値を返す
    const auto frame = [&](int command) {
        RECT client{}, button{};
        GetClientRect(toolbar, &client);
        SendMessageW(toolbar, TB_GETRECT, command, reinterpret_cast<LPARAM>(&button));
        const HDC screen = GetDC(nullptr);
        const iv::UniqueMemoryDc dc(CreateCompatibleDC(screen));
        const iv::UniqueBitmap bitmap(CreateCompatibleBitmap(screen, client.right, client.bottom));
        ReleaseDC(nullptr, screen);
        const HGDIOBJ previous = SelectObject(dc.Get(), bitmap.Get());
        FillRect(dc.Get(), &client, GetSysColorBrush(COLOR_BTNFACE));
        SendMessageW(toolbar, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc.Get()), PRF_CLIENT | PRF_ERASEBKGND);
        const double background = Light(GetSysColor(COLOR_BTNFACE));
        const auto thickness = [&](LONG x, LONG y, LONG dx, LONG dy) {
            int count = 0;
            for (; count < 8; x += dx, y += dy, ++count) {
                const double value = Light(GetPixel(dc.Get(), x, y));
                if (std::max(value, background) / std::min(value, background) < 3) break;
            }
            return count;
        };
        const LONG x = (button.left + button.right) / 2, y = (button.top + button.bottom) / 2;
        const int result = std::min({thickness(button.left, y, 1, 0), thickness(button.right - 1, y, -1, 0), thickness(x, button.top, 0, 1), thickness(x, button.bottom - 1, 0, -1)});
        SelectObject(dc.Get(), previous);
        return result;
    };
    CHECK(frame(IDC_OPEN) == 0 && frame(IDC_LIST) == 0);
    app.Key(VK_TAB);
    CHECK(app.Until([&] { return GetFocus() == toolbar; }));
    CHECK(frame(IDC_OPEN) >= thick && frame(IDC_LIST) == 0);
    PostMessageW(toolbar, WM_KEYDOWN, VK_RIGHT, 1);
    CHECK(app.Until([&] { return SendMessageW(toolbar, TB_GETHOTITEM, 0, 0) == 1; }));
    CHECK(frame(IDC_OPEN) == 0 && frame(IDC_LIST) >= thick);
    app.Until([&] { return !GetUpdateRect(toolbar, nullptr, FALSE); });
    app.Key(VK_ESCAPE);
    app.Until([&] { return GetFocus() != toolbar; });
    CHECK(frame(IDC_OPEN) == 0 && frame(IDC_LIST) == 0);
}

TEST(ReturnedDriveIsReadAgain)
{
    const Album album(1);
    const auto missing = std::make_shared<std::atomic<bool>>(true);
    iv::MainWindow::Options options;
    options.readFolder = [=](const std::wstring& path, const std::stop_token& stop) {
        if (*missing) throw iv::LoadFailure(iv::LoadError::DriveMissing, "test");
        return iv::ReadFolder(path, stop);
    };
    Local app(options);
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return HasError(app.window, iv::LoadError::DriveMissing) && app.window.Settled(); }));
    *missing = false;
    DEV_BROADCAST_VOLUME volume{sizeof volume, DBT_DEVTYP_VOLUME};
    const int letter = towlower(album.Path(1)[0]) - L'a';
    volume.dbcv_unitmask = 1u << ((letter + 1) % 26);
    SendMessageW(app.window.Handle(), WM_DEVICECHANGE, DBT_DEVICEARRIVAL, reinterpret_cast<LPARAM>(&volume)); // 別のドライブ
    CHECK(app.window.Settled() && HasError(app.window, iv::LoadError::DriveMissing));
    volume.dbcv_unitmask = 1u << letter;
    SendMessageW(app.window.Handle(), WM_DEVICECHANGE, DBT_DEVICEARRIVAL, reinterpret_cast<LPARAM>(&volume));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
}

TEST(AlreadyListedFolderIsAnnounced)
{
    const Album album(4);
    Local app;
    iv::MainWindow& window = app.window;
    const auto open = [&](const std::vector<std::wstring>& paths, const char* shown) {
        window.OpenFolders(paths);
        CHECK(app.Until([&] { return window.Settled() && window.State().Folder().ends_with(shown) && app.Shows("1.jpg"); }));
    };
    const auto press = [&](int command) {
        CHECK(NoticeButton(window, command) != nullptr);
        SendMessageW(NoticeButton(window, command), BM_CLICK, 0, 0);
    };
    const std::wstring one = L"「1」はすでに一覧にあります";
    open({album.Path(1), album.Path(1)}, "\\1"); // 新しいものを2度渡しただけ
    CHECK(window.Folders().Count() == 1 && NoticeLine(window).empty());

    open({album.Path(1)}, "\\1");
    CHECK(NoticeLine(window) == one && NoticeButton(window, IDC_RELOAD_LISTED) && NoticeButton(window, IDC_DISMISS) && !NoticeButton(window, IDC_RELOAD));
    window.ShowList(); // 閉じるまで残る
    CHECK(NoticeLine(window) == one);
    open({album.Path(2)}, "\\2");
    CHECK(NoticeLine(window) == one);
    press(IDC_DISMISS);
    CHECK(NoticeLine(window).empty() && window.Folders().Count() == 2);

    // 「再読み込み」で、知らせたものだけを読み直す
    open({album.Path(2), album.Path(1), album.Path(3), album.Path(1)}, "\\2");
    CHECK(NoticeLine(window) == L"2件のフォルダーは、すでに一覧にあります" && window.Folders().Count() == 3);
    for (const wchar_t* name : {L"1\\9.jpg", L"2\\9.jpg", L"3\\9.jpg"}) album.root.Write(name, MakeJpeg(600, 400));
    press(IDC_RELOAD_LISTED);
    CHECK(app.Until([&] { return window.Settled() && window.State().Position().Count() == 5; }));
    const auto pages = [&](size_t index) { return window.Folders().At(index).pages->size(); };
    CHECK(pages(0) == 4 && pages(1) == 5 && pages(2) == 5 && NoticeLine(window).empty()); // 3 は、もともと5枚

    // 親を渡しても、すでにあるサブフォルダーを数える。新しい知らせに置き換わる
    open({album.Path(3)}, "\\3");
    CHECK(NoticeLine(window) == L"「3」はすでに一覧にあります");
    window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return window.Settled() && window.Folders().Count() == 4; }));
    CHECK(NoticeLine(window) == L"3件のフォルダーは、すでに一覧にあります");

    // 外したものと、別に読み直したものは、知らせから除く
    window.ShowList();
    window.RemoveFolder(2);
    CHECK(NoticeLine(window) == L"2件のフォルダーは、すでに一覧にあります");
    window.Tiles().Select({0}, 0);
    window.Reload();
    CHECK(app.Until([&] { return window.Settled(); }));
    CHECK(app.Until([&] { return NoticeLine(window) == L"「2」はすでに一覧にあります"; }));
    window.ReloadAll();
    CHECK(app.Until([&] { return window.Settled() && NoticeLine(window).empty(); }));
}

TEST(FailedListedFolderIsNotAnnounced)
{
    const Nas nas(2);
    nas.state->folderError = iv::LoadError::Unreachable;
    Local app(nas.Options());
    iv::MainWindow& window = app.window;
    window.OpenFolders(nas.Paths(2));
    CHECK(app.Until([&] { return window.Folders().Count() == 2 && HasError(window, iv::LoadError::Unreachable); }));
    window.OpenFolder(nas.Paths(2)[0]); // 自動で読み直している
    CHECK(app.Until([&] { return window.Settled() && HasError(window, iv::LoadError::Unreachable); }));
    CHECK(!NoticeButton(window, IDC_DISMISS));
    nas.state->folderError = iv::LoadError::None;
    window.OpenFolders(nas.Paths(2)); // 表示しない 2 は読み直さないので、知らせる
    CHECK(app.Until([&] { return window.Settled() && NoticeLine(window) == L"「2」はすでに一覧にあります"; }));
    SendMessageW(NoticeButton(window, IDC_RELOAD_LISTED), BM_CLICK, 0, 0);
    CHECK(app.Until([&] { return window.Settled() && window.Folders().At(1).status == iv::FolderStatus::Ready && NoticeLine(window).empty(); }));
}

TEST(AlreadyListedNoticeWorksByKeyboard)
{
    const Album album(1);
    const std::wstring name = L"とても長い名前の付いた写真のフォルダー2026年";
    std::filesystem::rename(album.Path(1), album.root.Path() / name);
    Local app;
    iv::MainWindow& window = app.window;
    for (int i = 0; i < 2; ++i) {
        window.OpenFolder((album.root.Path() / name).wstring());
        CHECK(app.Until([&] { return window.Settled() && app.Shows("1.jpg"); }));
    }
    CHECK(NoticeLine(window) == L"「とても長い名前の付いた写真のフォルダー…」はすでに一覧にあります");
    const HWND bar = FindWindowExW(window.Handle(), nullptr, L"ImageViewerBar", nullptr);
    const int thick = iv::ScaleForDpi(3, GetDpiForWindow(bar));
    for (int i = 0; i < 6 && GetFocus() != NoticeButton(window, IDC_RELOAD_LISTED); ++i) {
        PostMessageW(GetFocus(), WM_KEYDOWN, VK_TAB, 1);
        app.Until([] { return true; });
    }
    CHECK(GetFocus() == NoticeButton(window, IDC_RELOAD_LISTED) && FocusRing(window, GetFocus()) >= thick);
    PostMessageW(GetFocus(), WM_KEYDOWN, VK_TAB, 1);
    CHECK(app.Until([&] { return GetFocus() == NoticeButton(window, IDC_DISMISS); }));
    CHECK(FocusRing(window, GetFocus()) >= thick);
    PostMessageW(GetFocus(), WM_KEYDOWN, VK_RETURN, 1);
    CHECK(app.Until([&] { return NoticeLine(window).empty() && GetFocus() == window.View().Handle(); }));
}

TEST(FailedParentExpandsOnReload)
{
    const Nas nas(3);
    nas.state->folderError = iv::LoadError::DriveMissing;
    Local app(nas.Options());
    app.window.OpenFolder(L"\\\\nas\\");
    CHECK(app.Until([&] { return HasError(app.window, iv::LoadError::DriveMissing) && app.window.Folders().Count() == 1; }));
    // 親の中を調べる処理は実際のフォルダーを読むので、一時フォルダーの親で確かめる
    app.window.RemoveFolder(0);
    const auto fail = std::make_shared<std::atomic<bool>>(true);
    iv::MainWindow::Options options;
    options.readFolder = [=](const std::wstring& path, const std::stop_token& stop) {
        if (*fail) throw iv::LoadFailure(iv::LoadError::DriveMissing, "test");
        return iv::ReadFolder(path, stop);
    };
    Local other(options);
    other.window.OpenFolder(nas.album.root.Path().wstring());
    CHECK(other.Until([&] { return HasError(other.window, iv::LoadError::DriveMissing); }));
    *fail = false;
    other.Key(VK_F5);
    CHECK(other.Until([&] { return other.window.Folders().Count() == 3 && other.Shows("1.jpg") && other.window.Settled(); }));
    CHECK(Names(other.window) == L"1 2 3 ");
}

TEST(TileButtonReloads)
{
    const Nas nas(5);
    nas.state->folderError = iv::LoadError::NotFound;
    Local app(nas.Options());
    app.window.OpenFolders(nas.Paths(5));
    CHECK(app.Until([&] { return app.window.Folders().Count() == 5 && app.window.Settled(); }));
    app.window.ShowList();
    iv::FolderTiles& tiles = app.window.Tiles();
    nas.state->folderError = iv::LoadError::None;
    const RECT button = tiles.ButtonRect(3);
    CHECK(!IsRectEmpty(&button));
    NMITEMACTIVATE click{};
    click.hdr = {tiles.List(), 0, static_cast<UINT>(NM_CLICK)};
    click.iItem = 3;
    click.ptAction = {(button.left + button.right) / 2, button.top - 20}; // ボタンの外
    SendMessageW(tiles.Handle(), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
    CHECK(app.window.Settled());
    click.ptAction.y = (button.top + button.bottom) / 2;
    SendMessageW(tiles.Handle(), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&click));
    CHECK(app.Until([&] { return app.window.FindThumbnail(3) != nullptr; }));
    CHECK(app.window.ListShown() && app.window.Folders().At(2).error == iv::LoadError::NotFound);
    app.Key(VK_HOME);
    app.Key(VK_F5); // 選択中のフォルダー
    CHECK(app.Until([&] { return app.window.FindThumbnail(0) != nullptr; }));
    CHECK(app.window.Folders().At(1).error == iv::LoadError::NotFound);
}

namespace {

// 番号が allowed までのフォルダーだけを読めるようにする
struct Gate {
    std::shared_ptr<std::atomic<int>> allowed = std::make_shared<std::atomic<int>>(0);

    iv::MainWindow::Options Options() const
    {
        iv::MainWindow::Options options;
        options.completedTime = options.troubleTime = std::chrono::minutes(1);
        options.readFolder = [allowed = allowed](const std::wstring& path, const std::stop_token& stop) {
            const int number = _wtoi(iv::FolderName(path).c_str());
            WaitUntil([&] { return stop.stop_requested() || number <= *allowed; });
            return iv::ReadFolder(path, stop);
        };
        return options;
    }
};

COLORREF NoticeColor(iv::MainWindow& window)
{
    const iv::UniqueMemoryDc dc(CreateCompatibleDC(nullptr));
    const HDC screen = GetDC(nullptr);
    const HBITMAP bitmap = CreateCompatibleBitmap(screen, 8, 8);
    ReleaseDC(nullptr, screen);
    const HGDIOBJ previous = SelectObject(dc.Get(), bitmap);
    SendMessageW(window.Notices().Handle(), WM_ERASEBKGND, reinterpret_cast<WPARAM>(dc.Get()), 0);
    const COLORREF color = GetPixel(dc.Get(), 1, 1);
    SelectObject(dc.Get(), previous);
    DeleteObject(bitmap);
    return color;
}

} // namespace

TEST(OpeningFoldersShowsProgressAndCompletion)
{
    const Album album(4);
    const Gate gate;
    Local app(gate.Options(), true);
    iv::MainWindow& window = app.window;
    *gate.allowed = 2;
    window.OpenFolders({album.Path(1), album.Path(2), album.Path(3), album.Path(4)});
    CHECK(app.Until([&] { return app.Shows("1.jpg") && NoticeLine(window) == L"フォルダーを読み込み中 2/4"; })); // 最初のフォルダーは、もう見られる
    CHECK(NoticeButton(window, IDC_CANCEL_LOADING) && window.Notices().Shown().progress == 500 && !window.Notices().Shown().done);
    const COLORREF normal = NoticeColor(window);
    app.Key(VK_F11); // 全画面では、画像を隠さない
    CHECK(app.Until([&] { return !window.Notices().Visible(); }));
    app.Key(VK_F11);
    CHECK(app.Until([&] { return NoticeLine(window) == L"フォルダーを読み込み中 2/4"; }));
    window.ShowList();
    CHECK(NoticeLine(window) == L"フォルダーを読み込み中 2/4");
    *gate.allowed = 4;
    CHECK(app.Until([&] { return NoticeLine(window) == L"4件のフォルダーを読み込みました"; }));
    CHECK(window.Folders().Count() == 4 && window.Notices().Shown().done && !NoticeButton(window, IDC_CANCEL_LOADING) && window.Notices().Shown().progress < 0);
    CHECK(NoticeColor(window) == (iv::HighContrast() ? GetSysColor(COLOR_HIGHLIGHT) : iv::kDoneBackground) && NoticeColor(window) != normal);

    *gate.allowed = 1; // すべて再読み込みも、同じように知らせる
    window.ReloadAll();
    CHECK(app.Until([&] { return NoticeLine(window).starts_with(L"1/4 完了"); }));
    CHECK(window.Notices().Shown().progress == 250);
    *gate.allowed = 4;
    CHECK(app.Until([&] { return NoticeLine(window) == L"4件のフォルダーを再読み込みしました" && window.Notices().Shown().done; }));
    std::filesystem::rename(album.Path(4), album.Path(9));
    window.ReloadAll();
    CHECK(app.Until([&] { return NoticeLine(window) == L"3件を再読み込みしました。1件は読み込めませんでした" && !window.Notices().Shown().done; }));
}

TEST(OpeningSubfoldersShowsProgress)
{
    const Album album(5);
    const Gate gate;
    iv::MainWindow::Options options = gate.Options();
    options.completedTime = std::chrono::milliseconds(500);
    Local app(options, true);
    *gate.allowed = 2;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"フォルダーを読み込み中 2/5"; }));
    *gate.allowed = 5;
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"5件のフォルダーを読み込みました"; }));
    CHECK(app.Until([&] { return !app.window.Notices().Visible(); })); // しばらくすると消える
    CHECK_EQ(app.window.Folders().Count(), 5u);
}

TEST(OpeningCanBeCancelled)
{
    const Album album(4);
    const Gate gate;
    Local app(gate.Options(), true);
    iv::MainWindow& window = app.window;
    const std::vector<std::wstring> paths{album.Path(1), album.Path(2), album.Path(3), album.Path(4)};
    window.OpenFolders(paths); // 1件も読めないうちに、一覧へ戻って中止する
    window.ShowList();
    CHECK(app.Until([&] { return NoticeLine(window) == L"フォルダーを読み込み中 0/4"; }));
    SendMessageW(NoticeButton(window, IDC_CANCEL_LOADING), BM_CLICK, 0, 0);
    CHECK(!window.Notices().Visible() && window.Settled() && window.Folders().Count() == 0);

    *gate.allowed = 2;
    window.OpenFolders(paths);
    CHECK(app.Until([&] { return app.Shows("1.jpg") && NoticeLine(window) == L"フォルダーを読み込み中 2/4"; }));
    SendMessageW(NoticeButton(window, IDC_CANCEL_LOADING), BM_CLICK, 0, 0);
    CHECK(!window.Notices().Visible());
    *gate.allowed = 4;
    CHECK(app.Until([&] { return window.Settled(); }));
    CHECK(Names(window) == L"1 2 " && app.Shows("1.jpg") && !window.Notices().Visible()); // 読み終えた分は残る
}

TEST(UnreadableFoldersAreCountedAfterOpening)
{
    const Album album(3);
    iv::MainWindow::Options options;
    options.completedTime = options.troubleTime = std::chrono::milliseconds(500);
    Local app(options, true);
    iv::MainWindow& window = app.window;
    window.OpenFolders({album.Path(1), album.Path(2), album.Path(9)});
    CHECK(app.Until([&] { return NoticeLine(window) == L"2件を読み込みました。1件は読み込めませんでした"; }));
    CHECK(!window.Notices().Shown().done && window.Folders().Count() == 3);
    CHECK(app.Until([&] { return !window.Notices().Visible(); }));
    window.OpenFolders({album.Path(2), album.Path(3), album.Path(1)}); // 登録済みの知らせは、その後に出す
    CHECK(app.Until([&] { return NoticeLine(window) == L"1件のフォルダーを読み込みました"; }));
    CHECK(app.Until([&] { return NoticeLine(window) == L"2件のフォルダーは、すでに一覧にあります"; }));
    window.OpenFolders({album.Path(2), album.Path(3)}); // 読み込んだものがなければ、完了は知らせない
    CHECK(app.Until([&] { return window.Settled() && NoticeLine(window) == L"2件のフォルダーは、すでに一覧にあります"; }));
}

TEST(ReloadAllShowsProgressAndStops)
{
    const Nas nas(6);
    Local app(nas.Options());
    app.window.OpenFolders(nas.Paths(6));
    CHECK(app.Until([&] { return app.window.Folders().Count() == 6 && app.window.Settled(); }));
    app.window.ShowList();
    RECT before{}, during{};
    GetWindowRect(app.window.Tiles().Handle(), &before);
    nas.state->folderStuck = true;
    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_RELOAD_ALL, 0);
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"0/6 完了、失敗 0"; }));
    GetWindowRect(app.window.Tiles().Handle(), &during);
    RECT notice{};
    GetWindowRect(app.window.Notices().Handle(), &notice);
    CHECK(during.bottom <= notice.top && during.bottom < before.bottom); // 最下段を隠さない
    SendMessageW(NoticeButton(app.window, IDC_CANCEL_LOADING), BM_CLICK, 0, 0);
    CHECK(!app.window.Notices().Visible() && app.window.Settled());
    GetWindowRect(app.window.Tiles().Handle(), &during);
    CHECK_EQ(during.bottom, before.bottom);
    for (size_t i = 0; i < 6; ++i) CHECK(app.window.Folders().At(i).status == iv::FolderStatus::Ready);
}

TEST(AllocationFailureOnReloadIsRecovered)
{
    const Nas nas(3);
    Local app(nas.Options());
    app.window.OpenFolders(nas.Paths(3));
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.Shows("1.jpg") && app.window.Settled(); }));
    int injected = 0;
    for (int i = 0; i < 60; ++i) {
        nas.state->folderError = i % 3 == 1 ? iv::LoadError::AccessDenied : iv::LoadError::None;
        const auto inject = [&](int failure, const auto& action) {
            g_allocationsUntilFailure = failure;
            action();
            injected += g_allocationsUntilFailure < 0;
            g_allocationsUntilFailure = -1;
        };
        if (i % 2) inject(i / 2, [&] { SendMessageW(app.window.Handle(), WM_COMMAND, IDC_RELOAD_ALL, 0); });
        else {
            SendMessageW(app.window.Handle(), WM_COMMAND, IDC_RELOAD_ALL, 0);
            inject(i / 2, [&] { // 結果を受け取る途中で失敗させる
                const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
                MSG message;
                while (std::chrono::steady_clock::now() < until)
                    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                        if (!app.window.PreTranslate(message)) DispatchMessageW(&message);
            });
        }
        CHECK(app.Until([&] { return app.window.Settled() && app.window.State().CurrentScreen() == iv::Screen::Page; }));
    }
    CHECK(injected > 20);
    nas.state->folderError = iv::LoadError::None;
    app.window.ReloadAll();
    CHECK(app.Until([&] { return app.window.Settled(); }));
    for (size_t i = 0; i < 3; ++i) CHECK(app.window.Folders().At(i).status == iv::FolderStatus::Ready && app.window.Folders().At(i).error == iv::LoadError::None);
}

TEST(ReloadButtonWorksByKeyboardAndAutomation)
{
    const TempFolder data;
    const Album album(2);
    const Automation automation;
    std::filesystem::rename(album.Path(1), album.Path(9));
    const App app(IV_APP_PATH, data);
    app.Drop({album.Path(1), album.Path(2)});
    CHECK(WaitUntil([&] { return app.ViewText().find(L"フォルダーが見つかりません") == 0; }));
    CHECK(WaitUntil([&] { return automation.Find(app.Main(), L"再読み込み") != nullptr; }));
    CHECK(!automation.Find(app.Main(), L"すべて再読み込み")); // 一覧モードだけ
    std::filesystem::rename(album.Path(9), album.Path(1));
    app.Key(VK_TAB);
    const HWND button = GetDlgItem(FindWindowExW(app.Main(), nullptr, L"ImageViewerNotice", nullptr), IDC_RELOAD);
    PostMessageW(button, WM_KEYDOWN, VK_RETURN, 1);
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg" && app.PageText() == L"1/3"; }));
    std::filesystem::rename(album.Path(2), album.Path(9));
    CHECK(automation.Press(app.Bar(), L"一覧"));
    CHECK(WaitUntil([&] { return automation.Find(app.Main(), L"すべて再読み込み") != nullptr; }));
    CHECK(automation.Press(app.Bar(), L"すべて再読み込み"));
    // 前の画像を残し、印と理由を付ける
    CHECK(WaitUntil([&] { return automation.Find(app.Tiles(), L"2 (フォルダーが見つかりません。移動または削除された可能性があります)") != nullptr; }));
    CHECK_EQ(app.Close(), 0);
}

namespace {

// 複製を使う設定。手元の空き容量に左右されないようにする
iv::MainWindow::Options WithCopies(const Nas& nas, const TempFolder& data)
{
    iv::MainWindow::Options options = nas.Options();
    options.stateFolder = data.Path().wstring();
    options.copies.folder = (data.Path() / L"copies").wstring();
    options.copies.freeSpace = [](const std::wstring&) { return std::optional<uint64_t>(100ull << 30); };
    return options;
}

// count 個のフォルダーを開き、すべて複製して閉じる
void MakeCopies(const Nas& nas, const TempFolder& data, int count, size_t images)
{
    Local app(WithCopies(nas, data));
    app.window.OpenFolders(nas.Paths(count));
    CHECK(app.Until([&] { return app.window.Folders().Count() == static_cast<size_t>(count) && app.Shows("1.jpg") && app.window.Settled(); }));
    CHECK(app.Until([&] { return app.window.Copies()->Idle() && app.window.Copies()->Count() == images; }));
}

} // namespace

TEST(CopiesAreShownWhileDisconnected)
{
    const Nas nas(2);
    const TempFolder data;
    MakeCopies(nas, data, 2, 7);
    nas.state->folderError = nas.state->pageError = iv::LoadError::Unreachable;
    Local app(WithCopies(nas, data));
    CHECK(app.Until([&] {
        return app.window.Folders().Count() == 2 && app.window.Folders().At(0).fromCopy && app.window.Folders().At(1).fromCopy && app.window.FindThumbnail(1) != nullptr;
    }));
    app.Key(VK_HOME);
    app.Key(VK_RETURN);
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    CHECK(app.Until([&] { return app.window.Settled(); }));
    app.texts = 0;
    app.Key(VK_END);
    CHECK(app.Until([&] { return app.Shows("3.jpg"); }));
    app.Key(VK_DOWN);
    CHECK(app.Until([&] { return app.window.State().Position().Count() == 4 && app.Shows("1.jpg"); }));
    CHECK_EQ(app.texts, 0);
    CHECK(app.Until([&] { return NoticeLine(app.window).ends_with(L"(複製を表示中)") && NoticeButton(app.window, IDC_RELOAD); }));

    nas.state->folderError = nas.state->pageError = iv::LoadError::None;
    app.Key(VK_F5);
    CHECK(app.Until([&] { return !app.window.Folders().At(1).fromCopy && !app.window.Notices().Visible(); }));
    CHECK(app.Shows("1.jpg") && app.texts == 0);
}

TEST(CopiesDoNotWaitForUnresponsiveLocation)
{
    const Nas nas(1);
    const TempFolder data;
    MakeCopies(nas, data, 1, 3);
    std::filesystem::remove(data.Path() / L"folders.txt"); // 一覧にないフォルダーを、改めて開く
    nas.state->folderStuck = nas.state->pageStuck = true;
    Local app(WithCopies(nas, data));
    CHECK(app.Until([&] { return app.window.Copies()->Idle(); }));
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    app.Key(VK_END);
    CHECK(app.Until([&] { return app.Shows("3.jpg"); }));
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"複製を表示し、保存場所を確認中"; }));
    app.Key(VK_F5); // 確認中でも、再読み込みを求めたらすぐに知らせる
    CHECK(app.Until([&] { return NoticeButton(app.window, IDC_CANCEL_LOADING) != nullptr; }));
    nas.state->folderStuck = nas.state->pageStuck = false;
    SetEvent(nas.state->release);
    CHECK(app.Until([&] { return !app.window.Folders().At(0).fromCopy && !app.window.Notices().Visible(); }));
    CHECK(app.Shows("3.jpg"));
}

TEST(UpdatedSourceReplacesShownCopy)
{
    const Nas nas(1);
    const TempFolder data;
    MakeCopies(nas, data, 1, 3);
    nas.album.root.Write(L"1\\1.jpg", MakeJpeg(900, 300));
    std::filesystem::remove(nas.album.Path(1) + L"\\2.jpg");
    Local app(WithCopies(nas, data));
    CHECK(app.Until([&] { return app.window.Folders().Count() == 1; }));
    app.Key(VK_RETURN);
    CHECK(app.Until([&] { return app.window.State().Position().Count() == 2 && app.Shows("1.jpg"); }));
    CHECK(app.Until([&] { return app.window.FindImage(0) && app.window.FindImage(0)->sourceSize == iv::Size{900, 300}; }));
    CHECK(app.Until([&] { return app.window.Copies()->Idle() && app.window.Copies()->Count() == 2; })); // 古い複製は残さない
}

TEST(StorageProblemsAreShownInStrip)
{
    const Nas nas(1);
    const TempFolder data;
    iv::MainWindow::Options options = WithCopies(nas, data);
    const auto space = std::make_shared<std::atomic<uint64_t>>(1ull << 30);
    options.copies.freeSpace = [space](const std::wstring&) { return std::optional<uint64_t>(space->load()); };
    options.copies.retryInterval = std::chrono::milliseconds(50);
    {
        Local app(options);
        app.window.OpenFolders(nas.Paths(1));
        CHECK(app.Until([&] { return app.Shows("1.jpg") && NoticeLine(app.window) == L"ディスクの空きが少ないため、複製を停止中"; }));
        app.Key(VK_F11);
        CHECK(app.Until([&] { return !app.window.Notices().Visible(); })); // 全画面では、見るのを妨げない
        app.Key(VK_ESCAPE);
        CHECK(app.Until([&] { return app.window.Notices().Visible(); }));
        *space = 100ull << 30;
        CHECK(app.Until([&] { return !app.window.Notices().Visible(); }));
    }
    data.Write(L"file", std::vector<uint8_t>(1));
    options.copies.folder = (data.Path() / L"file" / L"copies").wstring(); // フォルダーを作れない
    Local app(options);
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && NoticeLine(app.window) == L"複製先を使えません" && NoticeButton(app.window, IDC_SETTINGS); }));
}

TEST(ExitAsksWhenListCannotBeSaved)
{
    const Album album(1);
    const TempFolder data;
    data.Write(L"folders.txt", std::vector<uint8_t>());
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    const auto asked = std::make_shared<int>(0);
    const auto answer = std::make_shared<bool>(false);
    options.confirmExit = [=](HWND) { ++*asked; return *answer; };
    Local app(options);
    CHECK(app.Until([&] { return std::filesystem::exists(data.Path() / L"folders.damaged.txt") || !std::filesystem::exists(data.Path() / L"folders.txt"); }));
    app.window.OpenFolder(album.Path(1));
    const auto file = data.Path() / L"folders.txt";
    CHECK(app.Until([&] { return app.Shows("1.jpg") && std::filesystem::exists(file); }));
    iv::UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    app.window.ShowList();
    app.window.RemoveFolder(0);
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"フォルダーの一覧を保存できません。自動で再試行します"; }));
    const HWND window = app.window.Handle();
    SendMessageW(window, WM_CLOSE, 0, 0);
    CHECK(*asked == 1 && IsWindow(window)); // 取り消したら、そのまま使える
    lock = {};
    SendMessageW(window, WM_CLOSE, 0, 0);
    CHECK(*asked == 1 && !IsWindow(window)); // 保存できるようになったら、尋ねずに終わる
}

TEST(ExitDialogLeavesWithoutSaving)
{
    const Album album(2);
    const TempFolder data;
    const Automation automation;
    const App app(IV_APP_PATH, data);
    app.Drop(album.Path(1));
    const auto file = data.Path() / L"folders.txt";
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg" && std::filesystem::exists(file); }));
    const iv::UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    app.Drop(album.Path(2));
    const HWND strip = FindWindowExW(app.Main(), nullptr, L"ImageViewerNotice", nullptr);
    CHECK(strip != nullptr);
    CHECK(WaitUntil([&] { return IsWindowVisible(strip) != FALSE; }));
    PostMessageW(app.Main(), WM_CLOSE, 0, 0);
    HWND dialog = nullptr;
    CHECK(WaitUntil([&] {
        while ((dialog = FindWindowExW(nullptr, dialog, L"#32770", nullptr)) != nullptr) {
            DWORD id = 0;
            GetWindowThreadProcessId(dialog, &id);
            if (id == app.ProcessId() && IsWindowVisible(dialog)) return true;
        }
        return false;
    }));
    CHECK(automation.Find(dialog, L"再試行") != nullptr);
    CHECK(WaitUntil([&] { // 出た直後の画面には、押しても届かないことがある
        automation.Press(dialog, L"保存せずに終了");
        return WaitForSingleObject(app.Process(), 1000) == WAIT_OBJECT_0;
    }));
}

namespace {

HWND FindDialog(DWORD process)
{
    HWND dialog = nullptr;
    while ((dialog = FindWindowExW(nullptr, dialog, L"#32770", nullptr)) != nullptr) {
        DWORD id = 0;
        GetWindowThreadProcessId(dialog, &id);
        if (id == process && IsWindowVisible(dialog)) return dialog;
    }
    return nullptr;
}

std::wstring ItemText(HWND dialog, int id)
{
    wchar_t text[600]{};
    SendMessageW(GetDlgItem(dialog, id), WM_GETTEXT, 600, reinterpret_cast<LPARAM>(text));
    return text;
}
void SetItem(HWND dialog, int id, const std::wstring& text) { SendMessageW(GetDlgItem(dialog, id), WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str())); }
void Click(HWND dialog, int id) { SendMessageW(GetDlgItem(dialog, id), BM_CLICK, 0, 0); }
bool Enabled(HWND dialog, int id) { return IsWindowEnabled(GetDlgItem(dialog, id)) != FALSE; }

// 画面の中で選ばれている部品。別のアプリが前に出ると、選択が失われるので、画面を選び直して戻す
HWND FocusOf(HWND dialog)
{
    GUITHREADINFO info{sizeof info};
    GetGUIThreadInfo(GetWindowThreadProcessId(dialog, nullptr), &info);
    if (!info.hwndFocus) SendMessageW(dialog, WM_ACTIVATE, WA_ACTIVE, 0);
    return info.hwndFocus;
}

// 設定か履歴の画面を開き、別のスレッドから操作する。開いている間、このスレッドは画面の処理を続ける
void UseDialog(const std::function<void()>& open, const std::function<void(HWND)>& use)
{
    std::thread user([&] {
        HWND dialog = nullptr;
        if (CHECK(WaitUntil([&] { return (dialog = FindDialog(GetCurrentProcessId())) != nullptr; }))) {
            SendMessageW(dialog, WM_NULL, 0, 0);
            use(dialog);
            CHECK(WaitUntil([&] { return !IsWindow(dialog); }));
        }
        if (IsWindow(dialog)) PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    open();
    user.join();
}
void UseDialog(iv::MainWindow& window, const std::function<void(HWND)>& use, int command = IDC_SETTINGS)
{
    UseDialog([&] { SendMessageW(window.Handle(), WM_COMMAND, command, 0); }, use);
}

std::string FileText(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

size_t CopiedImages(const std::filesystem::path& folder)
{
    size_t count = 0;
    if (std::filesystem::exists(folder))
        for (const auto& entry : std::filesystem::recursive_directory_iterator(folder)) count += entry.path().extension() == L".img";
    return count;
}

} // namespace

TEST(SettingsAreAppliedWithoutRestart)
{
    const Nas nas(2);
    const TempFolder data;
    iv::MainWindow::Options options = WithCopies(nas, data);
    const std::filesystem::path before = options.copies.folder, after = data.Path() / L"選んだ場所";
    {
        Local app(options);
        app.window.OpenFolders(nas.Paths(1));
        CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Copies()->Idle() && app.window.Copies()->Count() == 3; }));
        const uint64_t limit = app.window.MemoryLimit();
        UseDialog(app.window, [&](HWND dialog) {
            CHECK(ItemText(dialog, IDC_MEMORY) == std::to_wstring(limit >> 20) && ItemText(dialog, IDC_CAPACITY) == L"50" && ItemText(dialog, IDC_DAYS) == L"14");
            CHECK(ItemText(dialog, IDC_FOLDER).empty() && IsDlgButtonChecked(dialog, IDC_COPY) && !IsDlgButtonChecked(dialog, IDC_SHRINK));
            SetItem(dialog, IDC_MEMORY, L"600");
            SetItem(dialog, IDC_FOLDER, after.wstring() + L"\\");
            SetItem(dialog, IDC_DAYS, L"30");
            Click(dialog, IDOK);
        });
        CHECK_EQ(app.window.MemoryLimit(), 600ull << 20);
        CHECK(app.Shows("1.jpg"));
        CHECK(app.Until([&] { return CopiedImages(before) == 0 && app.window.CurrentSettings().oldFolders.empty(); }));
        app.window.OpenFolders({nas.Paths(2)[1]}); // 新しく読んだものは、新しい場所に複製する
        CHECK(app.Until([&] { return app.window.Copies()->Idle() && app.window.Copies()->Count() == 4; }));
        CHECK_EQ(CopiedImages(after), 4u);
    }
    nas.state->folderError = nas.state->pageError = iv::LoadError::Unreachable;
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 2 && app.window.Folders().At(1).fromCopy; })); // 次の起動でも使う
    CHECK_EQ(app.window.MemoryLimit(), 600ull << 20);
    CHECK_EQ(app.window.CurrentSettings().copyDays, 30u);
}

TEST(SettingsListsShowEveryChoiceWhenOpened)
{
    Local app;
    UseDialog(app.window, [&](HWND dialog) {
        for (const int id : {IDC_KEEP_RATING, IDC_SHRINK_SIZE}) {
            const HWND list = GetDlgItem(dialog, id);
            SendMessageW(list, CB_SHOWDROPDOWN, TRUE, 0);
            COMBOBOXINFO info{sizeof info};
            CHECK(GetComboBoxInfo(list, &info));
            RECT area{};
            GetClientRect(info.hwndList, &area);
            const LRESULT count = SendMessageW(list, CB_GETCOUNT, 0, 0), height = SendMessageW(list, CB_GETITEMHEIGHT, 0, 0);
            CHECK(count > 1 && area.bottom >= count * height);
            SendMessageW(list, CB_SHOWDROPDOWN, FALSE, 0);
        }
        Click(dialog, IDCANCEL);
    });
}

TEST(HighRatedCopiesSurviveRestart)
{
    const Nas nas(2);
    const TempFolder data;
    iv::MainWindow::Options options = WithCopies(nas, data);
    const auto now = std::make_shared<std::atomic<uint64_t>>(1000 * 86400);
    options.copies.now = [now] { return now->load(); };
    options.copies.cleanupDelay = std::chrono::milliseconds(0);
    const std::string rated = iv::ToUtf8(nas.Paths(2)[0]), other = iv::ToUtf8(nas.Paths(2)[1]);
    const auto copied = [](const Local& app, const std::string& path) { return app.window.Copies()->HasCopies(path); };
    {
        Local app(options);
        app.window.OpenFolders(nas.Paths(2));
        CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Settled() && app.window.Copies()->Idle() && copied(app, rated) && copied(app, other); }));
        SendMessageW(app.window.Handle(), WM_COMMAND, IDC_RATE_NONE + 3, 0);
        CHECK_EQ(app.window.Records().Rating(iv::PathKey(rated)), 3);
        CHECK_EQ(app.window.CurrentSettings().keepRating, 4);
        UseDialog(app.window, [&](HWND dialog) {
            const HWND list = GetDlgItem(dialog, IDC_KEEP_RATING);
            CHECK(SendMessageW(list, CB_GETCOUNT, 0, 0) == 6 && ItemText(dialog, IDC_KEEP_RATING) == L"★4以上");
            SendMessageW(list, CB_SETCURSEL, 5, 0);
            CHECK(ItemText(dialog, IDC_KEEP_RATING) == L"★5");
            SendMessageW(list, CB_SETCURSEL, 3, 0);
            Click(dialog, IDOK);
        });
        CHECK_EQ(app.window.CurrentSettings().keepRating, 3);
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0); // 評価を保存する
    }
    *now += 20 * 86400;
    Local app(options);
    CHECK(app.Until([&] { return app.window.Copies()->Idle() && copied(app, rated) && !copied(app, other); })); // 評価を読む前に消し始めない
}

TEST(PickedFoldersOpenTogetherAndParentIsKept)
{
    const Album album(3), other(1);
    const TempFolder data;
    std::vector<std::wstring> starts, picked;
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.pickFolders = [&](HWND, const std::wstring& start) { return starts.push_back(start), picked; };
    bool loaded = false;
    options.editSettings = [&](HWND, const iv::SettingsContext&) { return loaded = true, std::optional<iv::Settings>(); };
    const std::wstring parent = std::filesystem::path(album.Path(1)).parent_path().wstring();
    const auto open = [](Local& app, size_t count, const std::vector<std::wstring>& seen) {
        SendMessageW(app.window.Handle(), WM_COMMAND, IDC_OPEN, 0);
        return app.Until([&] { return seen.size() == count; });
    };
    {
        Local app(options);
        CHECK(app.Until([&] { return SendMessageW(app.window.Handle(), WM_COMMAND, IDC_SETTINGS, 0), loaded; })); // 前の設定を読み終えるまでは、開かない
        picked = {album.Path(3), album.Path(1)};
        CHECK(open(app, 1, starts) && starts[0].empty()); // 初めてなので、Windows に任せる
        CHECK(app.Until([&] { return app.window.Folders().Count() == 2 && app.Shows("1.jpg"); }));
        CHECK(Names(app.window) == L"1 3 " && app.window.State().Folder().ends_with("\\1"));
        picked.clear(); // 取り消した
        CHECK(open(app, 2, starts) && starts[1] == parent);
        app.window.OpenFolder(other.Path(1)); // 選択画面で選んだものではない
        CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.window.Settled(); }));
        CHECK(open(app, 3, starts) && starts[2] == parent);
        CHECK_EQ(app.window.Folders().Count(), 3u);
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    }
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.window.Settled(); }));
    CHECK(open(app, 4, starts) && starts[3] == parent); // 次の起動でも使う
    std::filesystem::remove_all(parent);
    CHECK(open(app, 5, starts) && starts[4].empty()); // なくなっていた
}

TEST(UnresponsiveStartFolderDoesNotDelayPicker)
{
    const Album album(1);
    std::vector<std::wstring> starts;
    const auto release = std::make_shared<std::atomic<bool>>(false);
    const auto checks = std::make_shared<std::atomic<int>>(0);
    iv::MainWindow::Options options;
    options.pickFolders = [&](HWND, const std::wstring& start) { return starts.push_back(start), std::vector{album.Path(1)}; };
    options.folderExists = [=](const std::wstring&) {
        ++*checks;
        while (!*release) std::this_thread::yield();
        return true;
    };
    Local app(options);
    const auto open = [&] { SendMessageW(app.window.Handle(), WM_COMMAND, IDC_OPEN, 0); };
    open();
    CHECK(app.Until([&] { return starts.size() == 1 && app.Shows("1.jpg"); }));
    const auto begin = std::chrono::steady_clock::now();
    open();
    open(); // 待っている間にもう一度押しても、1つだけ開く
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::milliseconds(400) && starts.size() == 1); // 操作を止めない
    CHECK(app.Until([&] { return starts.size() == 2; }));
    CHECK(starts[1].empty() && *checks == 1);
    *release = true; // 遅れて届いた応答では、開かない
    app.Until([&] { return std::chrono::steady_clock::now() - begin > std::chrono::seconds(1); });
    CHECK_EQ(starts.size(), 2u);
}

TEST(SeveralFoldersArePickedInWindowsDialog)
{
    const Album album(3);
    const std::wstring parent = std::filesystem::path(album.Path(1)).parent_path().wstring();
    const iv::MainWindow window;
    std::vector<std::wstring> paths;
    const auto pick = [&](const std::wstring& text, int button) {
        UseDialog([&] { paths = iv::PickFolders(window.Handle(), parent); }, [&](HWND dialog) {
            HWND edit = nullptr;
            CHECK(WaitUntil([&] { return (edit = GetDlgItem(dialog, 1152)) != nullptr && IsWindowVisible(edit); }));
            SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text.c_str()));
            PostMessageW(GetDlgItem(dialog, button), BM_CLICK, 0, 0); // WM_COMMAND を送るだけでは、選べない
        });
    };
    pick(L"\"1\" \"3\"", IDOK); // 名前だけで選べるのは、start を開いているから
    std::ranges::sort(paths);
    CHECK(paths == (std::vector{album.Path(1), album.Path(3)}));
    pick(L"\"1\"", IDCANCEL);
    CHECK(paths.empty());
}

TEST(ShrinkSizeIsChosenFromMonitors)
{
    const TempFolder data;
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.copies.folder = (data.Path() / L"copies").wstring();
    options.monitorSizes = [] { return std::vector<iv::Size>{{1920, 1080}, {3000, 2000}}; };
    Local app(options);
    CHECK(app.Until([&] { return app.window.Settled(); }));
    const auto choice = [](HWND dialog) { return SendMessageW(GetDlgItem(dialog, IDC_SHRINK_SIZE), CB_GETCURSEL, 0, 0); };
    const auto choose = [](HWND dialog, WPARAM index) {
        SendMessageW(GetDlgItem(dialog, IDC_SHRINK_SIZE), CB_SETCURSEL, index, 0);
        SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(IDC_SHRINK_SIZE, CBN_SELCHANGE), reinterpret_cast<LPARAM>(GetDlgItem(dialog, IDC_SHRINK_SIZE)));
    };
    const auto sides = [](HWND dialog) { return ItemText(dialog, IDC_SHRINK_WIDTH) + L"x" + ItemText(dialog, IDC_SHRINK_HEIGHT); };
    UseDialog(app.window, [&](HWND dialog) {
        CHECK(!IsDlgButtonChecked(dialog, IDC_SHRINK) && !Enabled(dialog, IDC_SHRINK_SIZE) && !Enabled(dialog, IDC_SHRINK_WIDTH));
        Click(dialog, IDC_SHRINK);
        CHECK(choice(dialog) == 0 && sides(dialog) == L"3000x2000"); // 一番大きいモニター
        CHECK(Enabled(dialog, IDC_SHRINK_SIZE) && !Enabled(dialog, IDC_SHRINK_WIDTH) && !Enabled(dialog, IDC_SHRINK_HEIGHT));
        CHECK(SendMessageW(GetDlgItem(dialog, IDC_SHRINK_SIZE), CB_GETCOUNT, 0, 0) == 5); // モニター2つ、2560x1440、3840x2160、数値で指定
        choose(dialog, 4);
        CHECK(Enabled(dialog, IDC_SHRINK_WIDTH) && Enabled(dialog, IDC_SHRINK_HEIGHT) && sides(dialog) == L"3000x2000");
        SetItem(dialog, IDC_SHRINK_WIDTH, L"100");
        Click(dialog, IDOK);
        CHECK(WaitUntil([&] { return ItemText(dialog, IDC_MESSAGE).find(L"縮小する幅は、320〜16384") != std::wstring::npos; }));
        SetItem(dialog, IDC_SHRINK_WIDTH, L"2000");
        SetItem(dialog, IDC_SHRINK_HEIGHT, L"1500");
        Click(dialog, IDOK);
    });
    CHECK(app.window.CurrentSettings().shrink && app.window.CurrentSettings().shrinkSize == iv::Size(2000, 1500));
    UseDialog(app.window, [&](HWND dialog) {
        CHECK(choice(dialog) == 4 && sides(dialog) == L"2000x1500" && Enabled(dialog, IDC_SHRINK_WIDTH));
        choose(dialog, 1);
        CHECK(sides(dialog) == L"1920x1080" && !Enabled(dialog, IDC_SHRINK_WIDTH));
        Click(dialog, IDOK);
    });
    CHECK(app.window.CurrentSettings().shrinkSize == iv::Size(1920, 1080));
    UseDialog(app.window, [&](HWND dialog) { // オフにしても、選んだ大きさは残す
        Click(dialog, IDC_SHRINK);
        Click(dialog, IDOK);
    });
    CHECK(!app.window.CurrentSettings().shrink && app.window.CurrentSettings().shrinkSize == iv::Size(1920, 1080));
}

TEST(SettingsSlidersFollowNumbers)
{
    const TempFolder data;
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.copies.folder = (data.Path() / L"copies").wstring();
    Local app(options);
    CHECK(app.Until([&] { return app.window.Settled(); }));
    const uint64_t memory = app.window.MemoryLimit() >> 20;
    UseDialog(app.window, [&](HWND dialog) {
        const auto position = [&](int id) { return SendMessageW(GetDlgItem(dialog, id), TBM_GETPOS, 0, 0); };
        const auto last = [&](int id) { return SendMessageW(GetDlgItem(dialog, id), TBM_GETRANGEMAX, 0, 0); };
        const auto press = [&](int id, WPARAM key) { SendMessageW(GetDlgItem(dialog, id), WM_KEYDOWN, key, 1), SendMessageW(GetDlgItem(dialog, id), WM_KEYUP, key, 1); };
        CHECK(ItemText(dialog, IDC_MEMORY) == std::to_wstring(memory)); // 開いただけでは、刻みに合わせて値を変えない
        CHECK(position(IDC_CAPACITY_SLIDER) == 5 && position(IDC_DAYS_SLIDER) == 13 && position(IDC_HISTORY_DAYS_SLIDER) == 29);

        press(IDC_CAPACITY_SLIDER, VK_RIGHT);
        CHECK(ItemText(dialog, IDC_CAPACITY) == L"60");
        press(IDC_CAPACITY_SLIDER, VK_END);
        CHECK(ItemText(dialog, IDC_CAPACITY) == L"500");
        press(IDC_CAPACITY_SLIDER, VK_HOME);
        CHECK(ItemText(dialog, IDC_CAPACITY) == L"1");
        press(IDC_MEMORY_SLIDER, VK_END);
        CHECK(position(IDC_MEMORY_SLIDER) == last(IDC_MEMORY_SLIDER) && ItemText(dialog, IDC_MEMORY_RANGE).find(L"〜" + ItemText(dialog, IDC_MEMORY)) != std::wstring::npos);
        press(IDC_HISTORY_DAYS_SLIDER, VK_LEFT);
        CHECK(ItemText(dialog, IDC_HISTORY_DAYS) == L"29");

        SetItem(dialog, IDC_CAPACITY, L"123"); // 刻みの間の値は、そのまま残し、近い位置を示す
        CHECK(position(IDC_CAPACITY_SLIDER) == 12 && ItemText(dialog, IDC_CAPACITY) == L"123");
        SendMessageW(dialog, WM_HSCROLL, TB_ENDTRACK, reinterpret_cast<LPARAM>(GetDlgItem(dialog, IDC_CAPACITY_SLIDER))); // つまみに触れただけ
        CHECK(ItemText(dialog, IDC_CAPACITY) == L"123");
        SetItem(dialog, IDC_CAPACITY, L"9999"); // 範囲の外なら、動かさない
        CHECK(position(IDC_CAPACITY_SLIDER) == 12);
        SetItem(dialog, IDC_CAPACITY, L"123");

        Click(dialog, IDC_COPY); // 複製をやめると、変えられない
        CHECK(!Enabled(dialog, IDC_CAPACITY_SLIDER) && !Enabled(dialog, IDC_DAYS_SLIDER) && Enabled(dialog, IDC_MEMORY_SLIDER) && Enabled(dialog, IDC_HISTORY_DAYS_SLIDER));
        Click(dialog, IDC_COPY);
        CHECK(Enabled(dialog, IDC_CAPACITY_SLIDER));
        const Automation automation;
        CHECK(automation.NameOf(GetDlgItem(dialog, IDC_CAPACITY_SLIDER)) == L"容量の上限" && automation.NameOf(GetDlgItem(dialog, IDC_CAPACITY)).starts_with(L"容量の上限"));
        Click(dialog, IDOK);
    });
    const iv::Settings& settings = app.window.CurrentSettings();
    CHECK(settings.copyGb == 123 && settings.copyDays == 14 && settings.historyDays == 29);
}

TEST(SettingsOutsideRangeAreNotAccepted)
{
    const Album album(1);
    const TempFolder data;
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.copies.folder = (data.Path() / L"copies").wstring();
    Local app(options);
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    const iv::Settings before = app.window.CurrentSettings();
    UseDialog(app.window, [&](HWND dialog) {
        const auto rejected = [&](int id, const std::wstring& value, const std::wstring& reason) {
            const std::wstring previous = ItemText(dialog, id);
            SetItem(dialog, id, value);
            Click(dialog, IDOK);
            CHECK(WaitUntil([&] { return ItemText(dialog, IDC_MESSAGE).find(reason) != std::wstring::npos; }));
            CHECK(IsWindow(dialog) && WaitUntil([&] { return FocusOf(dialog) == GetDlgItem(dialog, id); })); // 直す場所を選ぶ
            SetItem(dialog, id, previous);
        };
        rejected(IDC_MEMORY, L"511", L"メモリの上限は、512〜");
        rejected(IDC_MEMORY, L"999999999", L"メモリの上限は、512〜");
        rejected(IDC_CAPACITY, L"501", L"容量の上限は、1〜500 の数で");
        rejected(IDC_CAPACITY, L"", L"容量の上限は、1〜500 の数で");
        rejected(IDC_DAYS, L"0", L"保存期間は、1〜365 の数で");
        rejected(IDC_HISTORY_DAYS, L"0", L"保存日数は、1〜365 の数で");
        rejected(IDC_HISTORY_DAYS, L"366", L"保存日数は、1〜365 の数で");
        rejected(IDC_FOLDER, L"copies", L"ドライブから始まる場所");
        rejected(IDC_FOLDER, L"\\\\nas\\copies", L"ネットワーク上の場所");
        rejected(IDC_FOLDER, album.Path(1), L"一覧にあるフォルダーと重なる");
        rejected(IDC_FOLDER, album.Path(1) + L"\\copies", L"一覧にあるフォルダーと重なる");
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0); // 先に設定画面を閉じてもらう
        CHECK(IsWindow(app.window.Handle()));
        SetItem(dialog, IDC_DAYS, L"20");
        Click(dialog, IDCANCEL);
    });
    CHECK(app.window.CurrentSettings() == before && !std::filesystem::exists(data.Path() / L"settings.txt"));
    CHECK(app.Shows("1.jpg"));
}

TEST(CopyingCanBeTurnedOff)
{
    const Nas nas(2);
    const TempFolder data;
    Local app(WithCopies(nas, data));
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Copies()->Idle() && app.window.Copies()->Count() == 3; }));
    UseDialog(app.window, [&](HWND dialog) {
        SetItem(dialog, IDC_CAPACITY, L"0"); // 変えられなくなった項目の間違いは、妨げない
        Click(dialog, IDC_COPY);
        for (const int id : {IDC_FOLDER, IDC_BROWSE, IDC_CAPACITY, IDC_DAYS, IDC_KEEP_RATING, IDC_SHRINK}) CHECK(!Enabled(dialog, id));
        CHECK(Enabled(dialog, IDC_MEMORY) && Enabled(dialog, IDC_COPY) && Enabled(dialog, IDOK));
        Click(dialog, IDOK);
    });
    CHECK(!app.window.CurrentSettings().copy && app.window.CurrentSettings().copyGb == 50);
    CHECK(app.Until([&] { return app.window.Copies()->Idle(); }));
    app.window.OpenFolders({nas.Paths(2)[1]});
    CHECK(app.Until([&] { return app.window.State().Position().Count() == 4 && app.window.Settled() && app.window.Copies()->Idle(); }));
    CHECK_EQ(app.window.Copies()->Count(), 3u); // 既にある分は残す
}

namespace {

// 複製のあるフォルダーに、小さな複製を足して count 件にする
void AddCopies(const TempFolder& data, uint64_t count)
{
    for (const auto& entry : std::filesystem::recursive_directory_iterator(data.Path() / L"copies")) {
        if (entry.path().filename() != L"index.txt") continue;
        iv::CopyIndex index = iv::ParseIndex(FileText(entry.path())).index;
        for (uint64_t number = 1000; index.copies.size() < count; ++number) {
            const std::string name = std::to_string(number);
            index.copies.push_back({number, name + ".jpg", 1, 1, 1, {}});
            std::ofstream(entry.path().parent_path() / (name + ".img"), std::ios::binary) << "x";
        }
        std::ofstream(entry.path(), std::ios::binary) << iv::FormatIndex(index);
        return;
    }
    CHECK(!"no index");
}

} // namespace

TEST(PreloadUsageIsShown)
{
    const TempFolder folder;
    for (int i = 1; i <= 3; ++i) folder.Write(std::to_wstring(i) + L".jpg", MakeJpeg(1200, 900));
    iv::MainWindow::Options options;
    options.memoryLimit = 1536ull << 20;
    Local app(options);
    const auto usage = [](uint64_t bytes) { return L"使用量 " + iv::ToWide(iv::FormatBytes(bytes)) + L"(今の上限 1.5 GB)"; };
    app.window.OpenFolder(folder.Path().wstring()); // 読み込みの結果は、設定画面を開いた後に届く
    UseDialog(app.window, [&](HWND dialog) {
        CHECK(WaitUntil([&] {
            const uint64_t used = app.window.Preload().UsedBytes();
            return used > 4 << 20 && ItemText(dialog, IDC_MEMORY_USAGE) == usage(used);
        }));
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Settled(); }));
}

TEST(CopiesAreClearedByKeyboard)
{
    const Nas nas(1);
    const TempFolder data;
    iv::MainWindow::Options options = WithCopies(nas, data);
    std::atomic<int> asked = 0;
    std::atomic<bool> answer = false;
    options.confirmClearCopies = [&](HWND, const iv::CopyStore::Storage& used, size_t unreachable) { return CHECK(used.count == 3 && unreachable == 0), ++asked, answer.load(); };
    Local app(options);
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Settled() && app.window.Copies()->Idle() && app.window.Copies()->Count() == 3; }));
    const iv::Settings before = app.window.CurrentSettings();
    UseDialog(app.window, [&](HWND dialog) {
        const HWND button = GetDlgItem(dialog, IDC_CLEAR_COPIES);
        CHECK(ItemText(dialog, IDC_COPY_USAGE) == L"使用量 1 MB(3 ファイル)" && ItemText(dialog, IDC_CLEAR_COPIES) == L"複製をすべて削除(&L)...");
        PostMessageW(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(GetDlgItem(dialog, IDC_SHRINK)), TRUE);
        CHECK(WaitUntil([&] { return FocusOf(dialog) == GetDlgItem(dialog, IDC_SHRINK); }));
        PostMessageW(GetDlgItem(dialog, IDC_SHRINK), WM_KEYDOWN, VK_TAB, 1);
        CHECK(WaitUntil([&] { return FocusOf(dialog) == button && FocusRing(dialog, button) >= iv::ScaleForDpi(3, GetDpiForWindow(dialog)); }));
        const auto press = [&] {
            PostMessageW(button, WM_KEYDOWN, VK_SPACE, 1);
            PostMessageW(button, WM_KEYUP, VK_SPACE, 1);
        };
        press();
        CHECK(WaitUntil([&] { return asked == 1; }));
        SendMessageW(dialog, WM_NULL, 0, 0);
        CHECK(app.window.Copies()->Count() == 3 && !app.window.Copies()->Used().clearing); // 取り消した
        answer = true;
        press();
        CHECK(WaitUntil([&] { return ItemText(dialog, IDC_COPY_USAGE) == L"使用量 0 MB(0 ファイル)" && ItemText(dialog, IDC_MESSAGE) == L"複製をすべて削除しました"; }));
        CHECK(asked == 2 && !Enabled(dialog, IDC_CLEAR_COPIES) && Enabled(dialog, IDOK));
        CHECK(WaitUntil([&] { return FocusOf(dialog) == GetDlgItem(dialog, IDC_HISTORY_DAYS); })); // 使えなくなったボタンに、選択を残さない
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0); // 取り消しても、消したものは戻らない
    });
    CHECK(app.Shows("1.jpg") && app.window.CurrentSettings() == before && CopiedImages(data.Path() / L"copies") == 0);
    app.Key(VK_F5); // 読み直しても、開き直すまでは複製しない
    CHECK(app.Until([&] { return app.window.Settled() && app.window.Copies()->Idle(); }));
    CHECK(app.window.Copies()->Count() == 0 && app.window.Folders().Count() == 1);
}

TEST(ClearingContinuesAfterSettingsClose)
{
    const Nas nas(1);
    const TempFolder data;
    MakeCopies(nas, data, 1, 3);
    AddCopies(data, 8000);
    nas.state->folderError = nas.state->pageError = iv::LoadError::Unreachable; // 確かめて、消えたファイルの分を先に消すのを防ぐ
    iv::MainWindow::Options options = WithCopies(nas, data);
    std::atomic<size_t> unreachable = 0;
    options.confirmClearCopies = [&](HWND, const iv::CopyStore::Storage&, size_t count) { return unreachable = count, true; };
    Local app(options);
    CHECK(app.Until([&] { return app.window.Copies()->Idle() && app.window.Copies()->Count() == 8000 && app.window.Folders().Count() == 1 && app.window.Folders().At(0).error != iv::LoadError::None; }));
    UseDialog(app.window, [&](HWND dialog) {
        Click(dialog, IDC_COPY); // 複製をオフにしても、消せる
        CHECK(Enabled(dialog, IDC_CLEAR_COPIES));
        PostMessageW(GetDlgItem(dialog, IDC_CLEAR_COPIES), BM_CLICK, 0, 0);
        CHECK(WaitUntil([&] { return ItemText(dialog, IDC_CLEAR_COPIES) == L"中止(&L)" && ItemText(dialog, IDC_COPY_USAGE).starts_with(L"削除しています(残り "); }));
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    CHECK_EQ(unreachable.load(), 1u);
    CHECK(app.window.Copies()->Used().clearing);
    UseDialog(app.window, [&](HWND dialog) {
        CHECK(ItemText(dialog, IDC_CLEAR_COPIES) == L"中止(&L)" && Enabled(dialog, IDC_CLEAR_COPIES));
        PostMessageW(GetDlgItem(dialog, IDC_CLEAR_COPIES), BM_CLICK, 0, 0);
        CHECK(WaitUntil([&] { return ItemText(dialog, IDC_MESSAGE).starts_with(L"削除を中止しました"); }, std::chrono::milliseconds(2000)));
        CHECK(ItemText(dialog, IDC_CLEAR_COPIES).starts_with(L"複製をすべて削除") && Enabled(dialog, IDC_CLEAR_COPIES));
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    const size_t rest = app.window.Copies()->Count();
    CHECK(rest > 0 && rest < 8000 && CopiedImages(data.Path() / L"copies") == rest);
}

TEST(ClearingDialogDefaultsToCancel)
{
    const Nas nas(1);
    const TempFolder data;
    MakeCopies(nas, data, 1, 3);
    nas.state->folderError = nas.state->pageError = iv::LoadError::Unreachable;
    Local app(WithCopies(nas, data));
    CHECK(app.Until([&] { return app.window.Copies()->Idle() && app.window.Folders().Count() == 1 && app.window.Folders().At(0).error != iv::LoadError::None; }));
    UseDialog(app.window, [&](HWND dialog) {
        PostMessageW(GetDlgItem(dialog, IDC_CLEAR_COPIES), BM_CLICK, 0, 0);
        HWND confirm = nullptr;
        CHECK(WaitUntil([&] {
            HWND window = nullptr;
            while ((window = FindWindowExW(nullptr, window, L"#32770", nullptr)) != nullptr)
                if (GetWindow(window, GW_OWNER) == dialog && IsWindowVisible(window)) return confirm = window, true;
            return false;
        }));
        const Automation automation;
        CHECK(WaitUntil([&] { return automation.Find(confirm, L"すべて削除") != nullptr; }));
        CHECK(automation.Find(confirm, L"複製をすべて削除しますか?") != nullptr);
        CHECK(automation.Find(confirm, L"見られなくなるフォルダーがあります(1件)。今は保存場所から読めません。\n\n1 MB(3 ファイル)を消します。元の画像、フォルダーの一覧、最後に見た位置、履歴、設定は消しません。\n"
                                       L"消した後は、保存場所につながっている間だけ画像を見られます。") != nullptr);
        PostMessageW(FocusOf(confirm), WM_KEYDOWN, VK_RETURN, 1); // 初めに選んであるのは「キャンセル」
        CHECK(WaitUntil([&] { return !IsWindow(confirm); }));
        CHECK(app.window.Copies()->Count() == 3 && !app.window.Copies()->Used().clearing);
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
}

TEST(SettingsButtonFixesCopyFolder)
{
    const Nas nas(1);
    const TempFolder data;
    iv::MainWindow::Options options = WithCopies(nas, data);
    data.Write(L"file", std::vector<uint8_t>(1));
    options.copies.folder = (data.Path() / L"file" / L"copies").wstring(); // フォルダーを作れない
    options.editSettings = [&](HWND, const iv::SettingsContext& context) {
        iv::Settings settings = context.settings;
        settings.copyFolder = iv::ToUtf8((data.Path() / L"ok").wstring());
        return std::optional(settings);
    };
    Local app(options);
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return NoticeButton(app.window, IDC_SETTINGS) != nullptr; }));
    SendMessageW(NoticeButton(app.window, IDC_SETTINGS), BM_CLICK, 0, 0);
    CHECK(app.Until([&] { return !app.window.Notices().Visible() && app.window.Copies()->Idle(); }));
    CHECK(app.window.Copies()->State() == iv::CopyStore::Status::Ok);
    CHECK(app.window.View().Handle() == GetFocus() || GetFocus() == nullptr); // 消えたボタンに、フォーカスを残さない
}

TEST(UnsavedSettingsAreReported)
{
    const TempFolder data;
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    const auto next = std::make_shared<uint64_t>(700);
    options.editSettings = [=](HWND, const iv::SettingsContext& context) {
        iv::Settings settings = context.settings;
        settings.memoryMb = *next;
        return std::optional(settings);
    };
    const auto asked = std::make_shared<int>(0);
    options.confirmExit = [=](HWND) { return ++*asked, false; };
    Local app(options);
    const auto file = data.Path() / L"settings.txt";
    const auto edit = [&] { return SendMessageW(app.window.Handle(), WM_COMMAND, IDC_SETTINGS, 0), true; };
    CHECK(app.Until([&] { return edit() && std::filesystem::exists(file); })); // 前の設定を読み終えるまでは、開かない
    CHECK(app.Until([&] { return FileText(file).find("memory-mb\t700") != std::string::npos; }));
    iv::UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    *next = 800;
    edit();
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"設定を保存できません。自動で再試行します"; }));
    CHECK_EQ(app.window.MemoryLimit(), 800ull << 20); // 保存できなくても、反映はする
    SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    CHECK(*asked == 1 && IsWindow(app.window.Handle()));
    lock = {};
    SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    CHECK(*asked == 1 && FileText(file).find("memory-mb\t800") != std::string::npos);
}

TEST(SettingsWorkByKeyboardAndAutomation)
{
    const Album album(1);
    const TempFolder data;
    Local app([&] {
        iv::MainWindow::Options options;
        options.stateFolder = data.Path().wstring();
        options.copies.folder = (data.Path() / L"copies").wstring();
        return options;
    }());
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    const Automation automation;
    CHECK(automation.Find(app.window.Handle(), L"設定") != nullptr);

    int opened = 0;
    std::thread user([&] {
        HWND dialog = nullptr;
        if (!CHECK(WaitUntil([&] { return (dialog = FindDialog(GetCurrentProcessId())) != nullptr; }))) return;
        ++opened;
        const int thick = iv::ScaleForDpi(3, GetDpiForWindow(dialog));
        // Tab で、画面の並びどおりに移る。選んでいる部品は、太い枠で囲む
        for (const int id : {IDC_MEMORY, IDC_MEMORY_SLIDER, IDC_COPY, IDC_FOLDER, IDC_BROWSE, IDC_CAPACITY, IDC_CAPACITY_SLIDER, IDC_DAYS, IDC_DAYS_SLIDER, IDC_KEEP_RATING, IDC_SHRINK,
                             IDC_HISTORY_DAYS, IDC_HISTORY_DAYS_SLIDER, IDOK, IDCANCEL, IDC_MEMORY}) {
            const HWND control = GetDlgItem(dialog, id);
            if (!CHECK(WaitUntil([&] { return FocusOf(dialog) == control && FocusRing(dialog, control) >= thick; }))) {
                const HWND actual = FocusOf(dialog);
                std::cerr << "  expected " << id << ", focus " << actual << " id " << GetDlgCtrlID(actual) << "\n";
            }
            PostMessageW(control, WM_KEYDOWN, VK_TAB, 1);
        }
        CHECK(WaitUntil([&] { return FocusOf(dialog) == GetDlgItem(dialog, IDC_MEMORY_SLIDER); }));
        SetItem(dialog, IDC_CAPACITY, L"70");
        PostMessageW(GetDlgItem(dialog, IDC_MEMORY_SLIDER), WM_KEYDOWN, VK_RETURN, 1);
        CHECK(WaitUntil([&] { return !IsWindow(dialog); }));
        if (IsWindow(dialog)) PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    BYTE keys[256]{}, control[256]{};
    GetKeyboardState(keys);
    std::copy(std::begin(keys), std::end(keys), control);
    control[VK_CONTROL] = 0x80;
    SetKeyboardState(control);
    const bool handled = app.window.PreTranslate({app.window.View().Handle(), WM_KEYDOWN, VK_OEM_COMMA, 1});
    SetKeyboardState(keys);
    user.join();
    CHECK(handled && opened == 1);
    CHECK_EQ(app.window.CurrentSettings().copyGb, 70u);
}

TEST(StartFailureAndExitAreLogged)
{
    const Album album(1);
    const TempFolder data;
    std::ofstream(data.Path() / L"settings.txt", std::ios::binary) << "ImageViewer-settings 1\nlog-files\t2\nend\n";
    std::ofstream(data.Path() / L"folders.txt", std::ios::binary) << iv::FormatState({{{iv::ToUtf8(album.Path(1)), {}}, {iv::ToUtf8((data.Path() / L"ない").wstring()), {}}}, 0});
    const auto logs = [&] {
        std::vector<std::filesystem::path> files;
        if (std::filesystem::exists(data.Path() / L"logs"))
            for (const auto& entry : std::filesystem::directory_iterator(data.Path() / L"logs")) files.push_back(entry.path());
        std::ranges::sort(files);
        return files;
    };
    for (int i = 0; i < 3; ++i) {
        App app(IV_APP_PATH, data);
        CHECK(WaitUntil([&] {
            const auto files = logs();
            return !files.empty() && FileText(files.back()).find("folder checked: NotFound ") != std::string::npos;
        }));
        CHECK_EQ(app.Close(), 0);
    }
    CHECK_EQ(logs().size(), 2u); // 設定ファイルの個数を使う
    const std::string text = FileText(logs().back());
    for (const char* part : {"ImageViewer " IV_VERSION_TEXT ", ", "Windows 10.0.", "] started\n", "log-files=2", "folder checked: ", " images ", "failure: FindFirstFileExW: ", "\\ない\n"}) {
        if (!CHECK(text.find(part) != std::string::npos)) std::cerr << "  " << part << "\n" << text;
    }
    CHECK(text.ends_with("] exiting: 0\n"));
}

TEST(SecondLaunchBringsSettingsForward)
{
    const TempFolder data;
    const App app(IV_APP_PATH, data);
    HWND dialog = nullptr;
    CHECK(WaitUntil([&] { // 前の設定を読み終えるまでは、開かない
        PostMessageW(app.Main(), WM_COMMAND, IDC_SETTINGS, 0);
        return WaitUntil([&] { return (dialog = FindDialog(app.ProcessId())) != nullptr; }, std::chrono::milliseconds(500));
    }));
    CHECK(GetLastActivePopup(app.Main()) == dialog && !IsWindowEnabled(app.Main()));
    std::wstring command = L"\"" IV_APP_PATH L"\" --data-folder \"" + data.Path().wstring() + L"\"";
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION second{};
    CHECK(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &second));
    const iv::UniqueHandle process(second.hProcess), thread(second.hThread);
    CHECK(WaitForSingleObject(process.Get(), 10000) == WAIT_OBJECT_0);
    CHECK(IsWindowVisible(dialog) && FindDialog(app.ProcessId()) == dialog); // 設定画面は、そのまま使える
    PostMessageW(app.Main(), WM_CLOSE, 0, 0); // 先に設定画面を閉じてもらう
    PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    CHECK(WaitUntil([&] { return !IsWindow(dialog) && IsWindowEnabled(app.Main()); }));
    CHECK(app.IsRunning());
    CHECK_EQ(app.Close(), 0);
}

namespace {

// 時刻を手で進める。
struct Clock {
    std::shared_ptr<uint64_t> now = std::make_shared<uint64_t>(100);

    iv::MainWindow::Options Options(std::chrono::milliseconds viewDelay = std::chrono::milliseconds(10)) const
    {
        iv::MainWindow::Options options;
        options.viewDelay = viewDelay;
        options.now = [now = now] { return *now; };
        return options;
    }
};

uint64_t ViewedAt(const iv::MainWindow& window, const std::wstring& path) { return window.Records().ViewedAt(iv::PathKey(iv::ToUtf8(path))); }

std::wstring TipOf(iv::FolderTiles& tiles, int index)
{
    wchar_t text[600]{};
    NMLVGETINFOTIPW tip{};
    tip.hdr = {tiles.List(), 0, static_cast<UINT>(LVN_GETINFOTIPW)};
    tip.pszText = text;
    tip.cchTextMax = 600;
    tip.iItem = index;
    SendMessageW(tiles.Handle(), WM_NOTIFY, 0, reinterpret_cast<LPARAM>(&tip));
    return text;
}

} // namespace

TEST(FoldersAreSortedByLastViewed)
{
    const Album album(4);
    const Clock clock;
    Local app(clock.Options());
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 4 && ViewedAt(app.window, album.Path(1)) == 100; }));
    *clock.now = 200;
    app.Key(VK_DOWN); // 離れるときに、1 の日時を更新する
    CHECK(app.Until([&] { return ViewedAt(app.window, album.Path(2)) == 200; }));
    CHECK_EQ(ViewedAt(app.window, album.Path(1)), 200u);
    *clock.now = 300;
    app.window.ShowList();
    CHECK(Names(app.window) == L"1 2 3 4 ");

    iv::FolderTiles& tiles = app.window.Tiles();
    const auto command = [&](int id) { SendMessageW(app.window.Handle(), WM_COMMAND, id, 0); };
    command(IDC_ORDER_NEWEST);
    CHECK(Names(app.window) == L"2 1 3 4 " && tiles.Selected() == 0); // 選択していたフォルダーのまま
    app.Key(VK_RETURN);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\2") && app.Shows("1.jpg"); }));
    *clock.now = 400;
    app.Key(VK_DOWN); // 一覧に見えている順に移る
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\1") && ViewedAt(app.window, album.Path(1)) == 400; }));
    CHECK(Names(app.window) == L"2 1 3 4 "); // 閲覧中は変えない
    *clock.now = 500;
    app.window.ShowList();
    CHECK(Names(app.window) == L"1 2 3 4 " && tiles.Selected() == 0);
    command(IDC_ORDER_OLDEST);
    CHECK(Names(app.window) == L"2 1 3 4 " && tiles.Selected() == 1);
    command(IDC_ORDER_MANUAL);
    CHECK(Names(app.window) == L"1 2 3 4 ");

    CHECK(TipOf(tiles, 0).starts_with(album.Path(1) + L"\r\n最終閲覧: 1970"));
    CHECK(TipOf(tiles, 3) == album.Path(4) + L"\r\n最終閲覧: なし");
}

TEST(TilesMoveOnlyInManualOrder)
{
    const Album album(3);
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.Shows("1.jpg"); }));
    app.window.ShowList();
    iv::FolderTiles& tiles = app.window.Tiles();
    RECT client{};
    GetClientRect(tiles.Handle(), &client);
    const POINT end{client.right / 4, client.bottom * 3 / 4};
    app.window.SetOrder(iv::FolderOrder::Newest);
    Drag(tiles, 0, end);
    CHECK(Names(app.window) == L"1 2 3 " && GetCapture() != tiles.Handle());
    CHECK(NoticeLine(app.window) == L"並び順が「手動」のときに並べ替えられます");
    app.window.PreTranslate({tiles.List(), WM_SYSKEYDOWN, VK_RIGHT, 1 << 29});
    CHECK(Names(app.window) == L"1 2 3 ");
    app.window.SetOrder(iv::FolderOrder::Manual);
    CHECK(NoticeLine(app.window).empty());
    Drag(tiles, 0, end);
    CHECK(Names(app.window) == L"2 3 1 ");
}

TEST(OnlyShownFoldersCountAsViewed)
{
    const Nas nas(2);
    const Clock clock;
    iv::MainWindow::Options options = nas.Options();
    options.viewDelay = std::chrono::milliseconds(10);
    options.now = clock.Options().now;
    nas.state->pageError = iv::LoadError::AccessDenied;
    {
        Local app(options);
        app.window.OpenFolders(nas.Paths(2));
        const auto failed = [&](const char* folder) { return app.window.State().Folder().ends_with(folder) && app.window.State().CurrentScreen() == iv::Screen::Error; };
        CHECK(app.Until([&] { return failed("\\1") && app.window.Folders().Count() == 2; }));
        app.Key(VK_DOWN);
        CHECK(app.Until([&] { return failed("\\2"); }));
        CHECK_EQ(app.window.Records().Count(), 0u); // 画像が出ていない
        nas.state->pageError = iv::LoadError::None;
        app.Key(VK_F5);
        CHECK(app.Until([&] { return ViewedAt(app.window, nas.Paths(2)[1]) == 100; }));
        CHECK_EQ(app.window.Records().Count(), 1u);
    }
    options.viewDelay = std::chrono::hours(1); // すぐに通り過ぎた
    Local app(options);
    app.window.OpenFolders(nas.Paths(2));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Folders().Count() == 2; }));
    app.Key(VK_DOWN);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\2") && app.Shows("1.jpg"); }));
    app.window.ShowList();
    CHECK_EQ(app.window.Records().Count(), 0u);
}

// 開いたまま何日も使っても、めくっている間は、見ているフォルダーの複製が期限切れにならない
TEST(PagingExtendsRetentionOfCopies)
{
    const Nas nas(1);
    const TempFolder data;
    const auto now = std::make_shared<std::atomic<uint64_t>>(1000 * 86400);
    iv::MainWindow::Options options = WithCopies(nas, data);
    options.copies.now = [now] { return now->load(); };
    options.viewDelay = std::chrono::milliseconds(10);
    options.saveDelay = std::chrono::milliseconds(20);
    Local app(options);
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Settled() && app.window.Copies()->Idle() && app.window.Copies()->Count() == 3; }));
    CHECK(app.Until([&] { return app.window.Records().Count() == 1; })); // 「見た」と数えた
    *now += 20 * 86400;
    app.Key(VK_RIGHT);
    CHECK(app.Until([&] {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(data.Path() / L"copies"))
            if (entry.path().filename() == L"index.txt" && FileText(entry.path()).find("access\t" + std::to_string(now->load())) != std::string::npos) return true;
        return false;
    }));
}

TEST(OrderAndRecordsSurviveRestart)
{
    const TempFolder data;
    const Album album(3);
    const Clock clock;
    iv::MainWindow::Options options = clock.Options();
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    {
        Local app(options);
        app.window.OpenFolders({album.Path(1), album.Path(2), album.Path(3)});
        CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && ViewedAt(app.window, album.Path(1)) == 100; }));
        *clock.now = 200;
        app.Key(VK_DOWN);
        app.Key(VK_DOWN);
        CHECK(app.Until([&] { return ViewedAt(app.window, album.Path(3)) == 200; }));
        CHECK(app.Until([&] { return FileText(data.Path() / L"records.txt").find("\\\\3\t200\t1.jpg\n") != std::string::npos; })); // 終了の処理を待たずに書く
        *clock.now = 300;
        app.window.ShowList();
        app.window.SetOrder(iv::FolderOrder::Newest);
        CHECK(Names(app.window) == L"3 1 2 ");
        app.window.RemoveFolder(1);
        CHECK_EQ(ViewedAt(app.window, album.Path(1)), 200u); // 一覧から外しても残る
        app.window.OpenFolder(album.Path(1));
        CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
        app.window.ShowList();
        app.Key(VK_END);
        CHECK(app.Until([&] { return app.window.Tiles().Selected() == 2; }));
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0); // 閉じるときに、最後の状態を保存する
    }
    const std::string saved = FileText(data.Path() / L"folders.txt");
    CHECK(saved.find("\\\\2\t") < saved.find("\\\\3\t") && saved.find("\\\\3\t") < saved.find("\\\\1\t")); // 手動の順
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3; }));
    CHECK(app.window.CurrentSettings().order == iv::FolderOrder::Newest && app.window.Folders().At(2).path.ends_with("\\2"));
    CHECK_EQ(app.window.Tiles().Selected(), 2u); // 選んでいたフォルダーも同じ
    app.window.SetOrder(iv::FolderOrder::Manual);
    CHECK(Names(app.window) == L"2 3 1 ");
}

TEST(AllocationFailureOnSortIsRecovered)
{
    const Album album(4);
    const Clock clock;
    Local app(clock.Options());
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 4 && ViewedAt(app.window, album.Path(1)) == 100; }));
    *clock.now = 200;
    app.Key(VK_DOWN);
    CHECK(app.Until([&] { return ViewedAt(app.window, album.Path(2)) == 200; }));
    *clock.now = 300;
    app.window.ShowList();
    int injected = 0;
    for (int i = 0; i < 60; ++i) {
        const bool newest = i % 2 == 0;
        g_allocationsUntilFailure = i / 2;
        SendMessageW(app.window.Handle(), WM_COMMAND, newest ? IDC_ORDER_NEWEST : IDC_ORDER_MANUAL, 0);
        injected += g_allocationsUntilFailure < 0;
        g_allocationsUntilFailure = -1;
        CHECK(app.Until([&] { return Names(app.window) == (newest ? L"2 1 3 4 " : L"1 2 3 4 "); }));
        CHECK_EQ(ListView_GetItemCount(app.window.Tiles().List()), 4);
    }
    CHECK(injected > 5);
}

TEST(OrderMenuWorksByKeyboard)
{
    const TempFolder data;
    const Album album(2);
    const App app(IV_APP_PATH, data);
    const Automation automation;
    app.Drop(album.root.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
    CHECK(WaitUntil([&] { return automation.Find(app.Bar(), L"並べ替え") == nullptr; })); // 一覧モードだけに出す
    CHECK(automation.Press(app.Bar(), L"一覧"));
    CHECK(WaitUntil([&] { return app.ListShown() && automation.IsEnabled(app.Bar(), L"並べ替え"); }));

    const auto open = [&] {
        PostMessageW(app.Main(), WM_COMMAND, IDC_ORDER, 0);
        HWND menu = nullptr;
        CHECK(WaitUntil([&] {
            while ((menu = FindWindowExW(nullptr, menu, L"#32768", nullptr)) != nullptr) {
                DWORD id = 0;
                GetWindowThreadProcessId(menu, &id);
                if (id == app.ProcessId() && IsWindowVisible(menu)) return true;
            }
            return false;
        }));
        return menu;
    };
    const auto checked = [](HWND menu, UINT command) {
        const auto handle = reinterpret_cast<HMENU>(SendMessageW(menu, MN_GETHMENU, 0, 0));
        return (GetMenuState(handle, command, MF_BYCOMMAND) & MF_CHECKED) != 0;
    };
    HWND menu = open();
    CHECK(checked(menu, IDC_ORDER_MANUAL) && !checked(menu, IDC_ORDER_NEWEST));
    for (const WPARAM key : {VK_DOWN, VK_DOWN, VK_RETURN}) PostMessageW(app.Main(), WM_KEYDOWN, key, 1);
    CHECK(WaitUntil([&] { return FileText(data.Path() / L"settings.txt").find("order\tnewest\n") != std::string::npos; }));
    menu = open();
    CHECK(checked(menu, IDC_ORDER_NEWEST) && !checked(menu, IDC_ORDER_MANUAL));
    PostMessageW(app.Main(), WM_KEYDOWN, VK_ESCAPE, 1);
    CHECK(WaitUntil([&] { return !IsWindow(menu) || !IsWindowVisible(menu); }));
    CHECK_EQ(app.Close(), 0);
}

TEST(UnsavedRecordsAreReported)
{
    const TempFolder data;
    const Album album(1);
    const Clock clock;
    iv::MainWindow::Options options = clock.Options();
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    data.Write(L"records.txt", {});
    Local app(options);
    CHECK(app.Until([&] { return std::filesystem::exists(data.Path() / L"records.damaged.txt"); })); // 空のファイルは、壊れたものとして扱う
    data.Write(L"records.txt", {});
    const iv::UniqueHandle lock(CreateFileW((data.Path() / L"records.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"履歴と最終閲覧日を保存できません。自動で再試行します"; }));
    CHECK(app.Shows("1.jpg"));
}

namespace {

HWND HistoryList(HWND dialog) { return GetDlgItem(dialog, IDC_HISTORY_LIST); }
int HistoryCount(HWND dialog) { return ListView_GetItemCount(HistoryList(dialog)); }
std::wstring HistoryText(HWND dialog, int item, int column)
{
    wchar_t text[600]{};
    ListView_GetItemText(HistoryList(dialog), item, column, text, 600);
    return text;
}
void SelectHistory(HWND dialog, const std::vector<int>& items)
{
    ListView_SetItemState(HistoryList(dialog), -1, 0, LVIS_SELECTED);
    for (const int item : items) ListView_SetItemState(HistoryList(dialog), item, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

// フォルダーを1件ずつ開いて見て、一覧に戻る。日時は 100、200、…
void ViewAll(Local& app, const Clock& clock, const std::vector<std::wstring>& paths)
{
    for (size_t i = 0; i < paths.size(); ++i) {
        *clock.now = (i + 1) * 100;
        app.window.OpenFolders({paths[i]});
        CHECK(app.Until([&] { return ViewedAt(app.window, paths[i]) == (i + 1) * 100; }));
        app.window.ShowList(); // 離れるときにも、日時を更新する
    }
}
void OpenFirst(Local& app)
{
    app.Key(VK_HOME);
    app.Key(VK_RETURN);
}
void RemoveAll(iv::MainWindow& window)
{
    while (window.Folders().Count() > 0) window.RemoveFolder(0);
}

} // namespace

TEST(HistoryOpensFolderAtLastViewed)
{
    const Album album(3);
    const Clock clock;
    Local app(clock.Options());
    ViewAll(app, clock, {album.Path(1), album.Path(2)});
    OpenFirst(app);
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    app.Key(VK_RIGHT);
    CHECK(app.Until([&] { return app.Shows("2.jpg"); }));
    *clock.now = 300;
    CHECK(app.Until([&] { return ViewedAt(app.window, album.Path(1)) >= 200; }));
    app.window.ShowList();
    app.window.RemoveFolder(0);
    const auto open = [&](int item) {
        UseDialog(app.window, [&](HWND dialog) {
            CHECK(HistoryCount(dialog) == 2 && ListView_GetNextItem(HistoryList(dialog), -1, LVNI_SELECTED) == 0);
            SelectHistory(dialog, {item});
            CHECK(WaitUntil([&] { return Enabled(dialog, IDOK); }));
            Click(dialog, IDOK);
        }, IDC_HISTORY);
    };
    UseDialog(app.window, [&](HWND dialog) {
        CHECK(HistoryText(dialog, 0, 0) == L"1" && HistoryText(dialog, 0, 1) == album.Path(1) && HistoryText(dialog, 0, 3).empty());
        CHECK(HistoryText(dialog, 1, 0) == L"2" && HistoryText(dialog, 1, 2).starts_with(L"1970") && HistoryText(dialog, 1, 3) == L"登録済み");
        SelectHistory(dialog, {0, 1});
        CHECK(WaitUntil([&] { return !Enabled(dialog, IDOK) && Enabled(dialog, IDC_HISTORY_ADD); })); // 開けるのは1件だけ
        SelectHistory(dialog, {1});
        CHECK(WaitUntil([&] { return Enabled(dialog, IDOK) && !Enabled(dialog, IDC_HISTORY_ADD); }));
        Click(dialog, IDCANCEL);
    }, IDC_HISTORY);
    CHECK(app.window.ListShown() && app.window.Folders().Count() == 1);
    open(0);
    CHECK(app.Until([&] { return app.Shows("2.jpg") && app.window.State().Folder().ends_with("\\1"); }));
    CHECK_EQ(app.window.Folders().Count(), 2u);
    open(1); // 登録済みなら、増やさずに切り替える
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.State().Folder().ends_with("\\2"); }));
    CHECK_EQ(app.window.Folders().Count(), 2u);

    app.window.ShowList();
    RemoveAll(app.window);
    std::filesystem::remove(std::filesystem::path(album.Path(1)) / L"2.jpg");
    UseDialog(app.window, [&](HWND dialog) {
        SelectHistory(dialog, {HistoryText(dialog, 0, 0) == L"1" ? 0 : 1});
        CHECK(WaitUntil([&] { return Enabled(dialog, IDOK); }));
        Click(dialog, IDOK);
    }, IDC_HISTORY);
    CHECK(app.Until([&] { return app.Shows("3.jpg"); })); // なくなっていたら、次の画像
}

TEST(HistoryKeepsUnreachableFolder)
{
    const Nas nas(1);
    const Clock clock;
    iv::MainWindow::Options options = nas.Options();
    options.viewDelay = std::chrono::milliseconds(10);
    options.now = clock.Options().now;
    Local app(options);
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    app.Key(VK_RIGHT);
    CHECK(app.Until([&] { return app.Shows("2.jpg") && ViewedAt(app.window, nas.Paths(1)[0]) == 100; }));
    app.window.ShowList();
    RemoveAll(app.window);
    nas.state->folderError = iv::LoadError::Unreachable;
    UseDialog(app.window, [&](HWND dialog) { Click(dialog, IDOK); }, IDC_HISTORY); // 初めから、一番上を選んでいる
    CHECK(app.Until([&] { return HasError(app.window, iv::LoadError::Unreachable); }));
    CHECK_EQ(app.window.Folders().Count(), 1u);
    nas.state->folderError = iv::LoadError::None;
    app.Key(VK_F5);
    CHECK(app.Until([&] { return app.Shows("2.jpg"); }));
}

TEST(HistoryRegistersSeveralFolders)
{
    const Album album(4);
    const Clock clock;
    Local app(clock.Options());
    ViewAll(app, clock, {album.Path(1), album.Path(2), album.Path(3), album.Path(4)});
    RemoveAll(app.window);
    UseDialog(app.window, [&](HWND dialog) {
        SelectHistory(dialog, {0, 2});
        CHECK(WaitUntil([&] { return Enabled(dialog, IDC_HISTORY_ADD) && !Enabled(dialog, IDOK); }));
        Click(dialog, IDC_HISTORY_ADD);
        CHECK(ItemText(dialog, IDC_HISTORY_MESSAGE) == L"2件を一覧に追加しました");
        CHECK(HistoryText(dialog, 0, 3) == L"登録済み" && HistoryText(dialog, 1, 3).empty() && HistoryText(dialog, 2, 3) == L"登録済み");
        CHECK(IsWindow(dialog) && !Enabled(dialog, IDC_HISTORY_ADD) && HistoryCount(dialog) == 4); // 続けて選べる
        SelectHistory(dialog, {0, 1, 2, 3});
        CHECK(WaitUntil([&] { return Enabled(dialog, IDC_HISTORY_ADD); }));
        Click(dialog, IDC_HISTORY_ADD);
        CHECK(ItemText(dialog, IDC_HISTORY_MESSAGE) == L"2件を一覧に追加しました"); // 登録済みの分は数えない
        Click(dialog, IDCANCEL);
    }, IDC_HISTORY);
    CHECK(app.window.ListShown() && Names(app.window) == L"4 2 3 1 ");
    CHECK_EQ(ListView_GetItemCount(app.window.Tiles().List()), 4);
    CHECK(app.Until([&] {
        for (size_t i = 0; i < 4; ++i)
            if (app.window.Folders().At(i).status != iv::FolderStatus::Ready) return false;
        return true;
    }));
}

TEST(HistoryIsDeleted)
{
    const TempFolder data;
    const Album album(4);
    const Clock clock;
    iv::MainWindow::Options options = clock.Options();
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    int asked = 0;
    bool answer = false;
    options.confirmClear = [&](HWND, size_t count) { return CHECK_EQ(count, 2u), ++asked, answer; };
    data.Write(L"records.txt", {});
    {
        Local app(options);
        const auto damaged = data.Path() / L"records.damaged.txt";
        CHECK(app.Until([&] { return std::filesystem::exists(damaged); }));
        ViewAll(app, clock, {album.Path(1), album.Path(2), album.Path(3), album.Path(4)});
        app.window.SetOrder(iv::FolderOrder::Newest);
        CHECK(Names(app.window) == L"4 3 2 1 ");
        UseDialog(app.window, [&](HWND dialog) {
            SelectHistory(dialog, {0, 2});
            CHECK(WaitUntil([&] { return Enabled(dialog, IDC_HISTORY_REMOVE) && !Enabled(dialog, IDOK); }));
            Click(dialog, IDC_HISTORY_REMOVE); // 確認しない
            CHECK(asked == 0 && HistoryCount(dialog) == 2 && HistoryText(dialog, 0, 0) == L"3" && HistoryText(dialog, 1, 0) == L"1");
            CHECK(ItemText(dialog, IDC_HISTORY_MESSAGE) == L"2件を履歴から削除しました");
            Click(dialog, IDC_HISTORY_CLEAR);
            CHECK(asked == 1 && HistoryCount(dialog) == 2); // 取り消した
            Click(dialog, IDCANCEL);
        }, IDC_HISTORY);
        CHECK_EQ(app.window.Folders().Count(), 4u); // 一覧のフォルダーは消さない
        CHECK(Names(app.window).starts_with(L"3 1 "));

        OpenFirst(app);
        CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
        answer = true;
        UseDialog(app.window, [&](HWND dialog) {
            Click(dialog, IDC_HISTORY_CLEAR);
            CHECK(asked == 2 && HistoryCount(dialog) == 0);
            CHECK(WaitUntil([&] { return !Enabled(dialog, IDOK) && !Enabled(dialog, IDC_HISTORY_CLEAR) && !Enabled(dialog, IDC_HISTORY_REMOVE); }));
            Click(dialog, IDCANCEL);
        }, IDC_HISTORY);
        app.Key(VK_RIGHT);
        CHECK(app.Until([&] { return app.Shows("2.jpg") && Gone(damaged); }));
        app.window.ShowList();
        CHECK_EQ(app.window.Records().Count(), 0u); // 閲覧中だったフォルダーを、離れるときに戻さない
        OpenFirst(app);
        CHECK(app.Until([&] { return app.window.Records().Count() == 1; })); // 開き直したら、また残す
        UseDialog(app.window, [&](HWND dialog) {
            Click(dialog, IDC_HISTORY_REMOVE);
            Click(dialog, IDCANCEL);
        }, IDC_HISTORY);
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    }
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 4; }));
    CHECK_EQ(app.window.Records().Count(), 0u);
}

TEST(ExpiredHistoryIsRemoved)
{
    const TempFolder data;
    const Album album(3);
    const Clock clock;
    iv::MainWindow::Options options = clock.Options();
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    options.editSettings = [](HWND, const iv::SettingsContext& context) {
        iv::Settings settings = context.settings;
        settings.historyDays = 1;
        return std::optional(settings);
    };
    {
        Local app(options);
        ViewAll(app, clock, {album.Path(1), album.Path(2)});
        app.window.RemoveFolder(0);
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    }
    *clock.now = 300 + 30 * 86400;
    Local app(options);
    CHECK(app.Until([&] { return app.window.Records().Count() == 1; })); // 起動して落ち着いたら消す
    CHECK_EQ(ViewedAt(app.window, album.Path(2)), 200u); // 一覧にある分は、並べ替えのために残す
    UseDialog(app.window, [&](HWND dialog) {
        CHECK_EQ(HistoryCount(dialog), 0); // 履歴には出さない
        Click(dialog, IDCANCEL);
    }, IDC_HISTORY);
    app.window.OpenFolder(album.Path(3));
    CHECK(app.Until([&] { return ViewedAt(app.window, album.Path(3)) > 200; }));
    app.window.ShowList();
    app.window.RemoveFolder(1);
    *clock.now += 2 * 86400;
    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_SETTINGS, 0);
    CHECK(app.window.Records().Count() == 1 && ViewedAt(app.window, album.Path(3)) == 0); // 日数を短くしたら、すぐに消す
}

TEST(AllocationFailureInHistoryIsRecovered)
{
    const Album album(3);
    const Clock clock;
    iv::MainWindow::Options options = clock.Options();
    int failAt = -1, injected = 0;
    bool removing = false;
    options.showHistory = [&](HWND, const iv::HistoryContext& context) -> std::optional<std::string> {
        std::vector<std::string> paths;
        for (const iv::HistoryEntry& entry : context.entries()) paths.push_back(entry.path);
        g_allocationsUntilFailure = failAt;
        (removing ? context.remove : context.add)(paths);
        injected += failAt >= 0 && g_allocationsUntilFailure < 0;
        g_allocationsUntilFailure = -1;
        return std::nullopt;
    };
    Local app(options);
    ViewAll(app, clock, {album.Path(1), album.Path(2), album.Path(3)});
    const auto history = [&] { SendMessageW(app.window.Handle(), WM_COMMAND, IDC_HISTORY, 0); };
    for (int i = 0; i < 60; ++i) {
        RemoveAll(app.window);
        failAt = i;
        history();
        failAt = -1;
        history(); // もう一度追加すれば、残りがそろう
        bool reloaded = false;
        CHECK(app.Until([&] {
            const iv::Library& folders = app.window.Folders();
            if (folders.Count() != 3 || ListView_GetItemCount(app.window.Tiles().List()) != 3) return false;
            for (size_t f = 0; f < 3; ++f) {
                if (folders.At(f).status == iv::FolderStatus::Ready) continue;
                // 読み始めるところで足りなければ、理由と「再読み込み」が出る。1回押せば読める
                if (folders.At(f).error == iv::LoadError::OutOfMemory && !std::exchange(reloaded, true))
                    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_RELOAD_ALL, 0);
                return false;
            }
            return true;
        }));
    }
    CHECK(injected > 20);
    injected = 0;
    app.window.SetOrder(iv::FolderOrder::Newest);
    removing = true;
    for (int i = 0; app.window.Records().Count() > 0 && i < 60; ++i) {
        failAt = i;
        history();
        CHECK(app.window.Records().Count() == 0 || app.window.Records().Count() == 3); // 一部だけ消えることはない
    }
    CHECK(injected > 0 && app.window.Records().Count() == 0);
}

TEST(HistoryWorksByKeyboardAndAutomation)
{
    const Album album(3);
    const Clock clock;
    Local app(clock.Options());
    ViewAll(app, clock, {album.Path(1), album.Path(2), album.Path(3)});
    app.window.RemoveFolder(1);
    const Automation automation;
    CHECK(automation.Find(app.window.Handle(), L"履歴") != nullptr);

    int opened = 0;
    std::thread user([&] {
        HWND dialog = nullptr;
        if (!CHECK(WaitUntil([&] { return (dialog = FindDialog(GetCurrentProcessId())) != nullptr; }))) return;
        ++opened;
        const HWND list = HistoryList(dialog);
        const int thick = iv::ScaleForDpi(3, GetDpiForWindow(dialog));
        CHECK(automation.Find(dialog, L"前に見たフォルダー(F)") != nullptr || automation.Find(dialog, L"前に見たフォルダー") != nullptr);
        SetWindowPos(dialog, nullptr, 0, 0, 1, 1, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE); // 一番小さくしても、重ならない
        RECT last{}, close{}, shown{};
        GetWindowRect(GetDlgItem(dialog, IDC_HISTORY_CLEAR), &last);
        GetWindowRect(GetDlgItem(dialog, IDCANCEL), &close);
        GetWindowRect(list, &shown);
        CHECK(last.right < close.left && shown.bottom < close.top && shown.bottom - shown.top > iv::ScaleForDpi(60, GetDpiForWindow(dialog)));
        SelectHistory(dialog, {1}); // 登録済みではないもの
        CHECK(WaitUntil([&] { return Enabled(dialog, IDC_HISTORY_ADD); }));
        for (const int id : {IDC_HISTORY_LIST, IDOK, IDC_HISTORY_ADD, IDC_HISTORY_REMOVE, IDC_HISTORY_CLEAR, IDCANCEL, IDC_HISTORY_LIST}) {
            const HWND control = GetDlgItem(dialog, id);
            if (!CHECK(WaitUntil([&] { return FocusOf(dialog) == control && FocusRing(dialog, control) >= thick; })))
                std::cerr << "  expected " << id << ", focus " << GetDlgCtrlID(FocusOf(dialog)) << ", frame " << FocusRing(dialog, control) << "\n";
            if (id != IDC_HISTORY_LIST || GetDlgItem(dialog, IDCANCEL) != FocusOf(dialog)) PostMessageW(control, WM_KEYDOWN, VK_TAB, 1);
        }
        CHECK(WaitUntil([&] { return FocusOf(dialog) == GetDlgItem(dialog, IDOK); }));
        SendMessageW(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(list), TRUE);
        SelectHistory(dialog, {0});
        PostMessageW(list, WM_KEYDOWN, VK_DELETE, 1);
        CHECK(WaitUntil([&] { return HistoryCount(dialog) == 2 && HistoryText(dialog, 0, 0) == L"2"; }));
        CHECK(WaitUntil([&] { return FocusOf(dialog) == list && ListView_GetNextItem(list, -1, LVNI_SELECTED) == 0; })); // 続けて消せる
        PostMessageW(list, WM_KEYDOWN, VK_RETURN, 1);
        CHECK(WaitUntil([&] { return !IsWindow(dialog); }));
        if (IsWindow(dialog)) PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    BYTE keys[256]{}, control[256]{};
    GetKeyboardState(keys);
    std::copy(std::begin(keys), std::end(keys), control);
    control[VK_CONTROL] = 0x80;
    SetKeyboardState(control);
    const bool handled = app.window.PreTranslate({app.window.Tiles().List(), WM_KEYDOWN, 'H', 1});
    SetKeyboardState(keys);
    user.join();
    CHECK(handled && opened == 1);
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.State().Folder().ends_with("\\2"); }));
}
TEST(EscapeReturnsToList)
{
    const Album album(2);
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 2 && app.Shows("1.jpg"); }));
    const HWND window = app.window.Handle(), view = app.window.View().Handle();
    const LONG_PTR normal = GetWindowLongPtrW(window, GWL_STYLE);
    const auto press = [&](HWND target, WPARAM key, bool repeated = false) { app.window.PreTranslate({target, WM_KEYDOWN, key, repeated ? 1 | 1 << 30 : 1}); };

    press(view, VK_ESCAPE);
    CHECK(app.window.ListShown() && app.window.Tiles().Selected() == 0);
    press(app.window.Tiles().List(), VK_ESCAPE); // 一覧では、何も起きない
    CHECK(app.window.ListShown() && app.window.Folders().Count() == 2);
    app.Key(VK_RETURN);
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));

    press(view, VK_F11);
    CHECK((GetWindowLongPtrW(window, GWL_STYLE) & WS_POPUP) != 0);
    press(view, VK_ESCAPE);
    CHECK(GetWindowLongPtrW(window, GWL_STYLE) == normal && !app.window.ListShown()); // 全画面の解除だけ
    press(view, VK_ESCAPE, true); // 押し続けている
    CHECK(!app.window.ListShown());

    press(view, VK_TAB);
    press(view, VK_ESCAPE); // バーのボタンから、画像に戻るだけ
    CHECK(!app.window.ListShown());
    press(view, VK_ESCAPE);
    CHECK(app.window.ListShown());
}

TEST(PositionIsShown)
{
    const TempFolder folder, single;
    FillFolder(folder);
    single.Write(L"1.jpg", MakeJpeg(600, 400));
    Local app;
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    const HWND bar = FindWindowExW(app.window.Handle(), nullptr, L"ImageViewerBar", nullptr), view = app.window.View().Handle();
    // 上端の横棒で、進んだ分の割合(%)。横棒がなければ 0
    const auto shown = [&] {
        RECT client{};
        GetClientRect(bar, &client);
        const HDC screen = GetDC(nullptr);
        const iv::UniqueMemoryDc dc(CreateCompatibleDC(screen));
        const iv::UniqueBitmap bitmap(CreateCompatibleBitmap(screen, client.right, client.bottom));
        ReleaseDC(nullptr, screen);
        const HGDIOBJ previous = SelectObject(dc.Get(), bitmap.Get());
        SendMessageW(bar, WM_ERASEBKGND, reinterpret_cast<WPARAM>(dc.Get()), 0);
        const COLORREF background = GetPixel(dc.Get(), 0, client.bottom - 1), first = GetPixel(dc.Get(), 0, 0);
        const int height = iv::ScaleForDpi(4, GetDpiForWindow(bar));
        CHECK(first == background || (GetPixel(dc.Get(), 0, height - 1) == first && GetPixel(dc.Get(), 0, height) == background));
        LONG x = 0;
        while (first != background && x < client.right && GetPixel(dc.Get(), x, 0) == first) ++x;
        SelectObject(dc.Get(), previous);
        return static_cast<int>(std::lround(100.0 * x / client.right));
    };
    const auto press = [&](WPARAM key) { app.window.PreTranslate({view, WM_KEYDOWN, key, 1}); };
    CHECK_EQ(shown(), 33);
    press(VK_RIGHT);
    CHECK_EQ(shown(), 67);
    press(VK_END);
    CHECK_EQ(shown(), 100);
    const std::pair<size_t, size_t> none{0, 0}, last{2, 3}, middle{1, 3};
    CHECK(app.window.View().ShownPosition() == none); // 全画面でなければ、画像には重ねない
    press(VK_F11);
    CHECK(app.window.View().ShownPosition() == last);
    press(VK_LEFT);
    CHECK(app.window.View().ShownPosition() == middle);
    CHECK(app.Until([&] { return app.Shows("10.jpg") || app.Shows("2.png"); }));
    press(VK_F11);
    CHECK(app.window.View().ShownPosition() == none);
    app.window.ShowList();
    CHECK_EQ(shown(), 0);
    app.window.OpenFolder(single.Path().wstring());
    CHECK(app.Until([&] { return app.window.State().Position().Count() == 1 && app.Shows("1.jpg"); }));
    CHECK_EQ(shown(), 0); // 1ページだけ
}

namespace {

// Ctrl を押しながらクリックしたときと同じく、indices だけを選ぶ。フォーカスは最後のものに移る
void Choose(iv::FolderTiles& tiles, const std::vector<int>& indices)
{
    ListView_SetItemState(tiles.List(), -1, 0, LVIS_SELECTED);
    for (const int index : indices) ListView_SetItemState(tiles.List(), index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

void SendWithControl(HWND window, WPARAM key)
{
    BYTE keys[256]{}, control[256]{};
    GetKeyboardState(keys);
    std::copy(std::begin(keys), std::end(keys), control);
    control[VK_CONTROL] = 0x80;
    control[VK_MENU] = 0;
    SetKeyboardState(control);
    SendMessageW(window, WM_KEYDOWN, key, 1);
    SetKeyboardState(keys);
}

using Indices = std::vector<size_t>;

} // namespace

TEST(SeveralTilesAreRemovedTogether)
{
    const Album album(8);
    iv::MainWindow::Options options;
    std::vector<size_t> asked;
    bool answer = false;
    std::function<void()> meanwhile = [] {};
    options.confirmRemove = [&](HWND, size_t count) {
        asked.push_back(count);
        meanwhile();
        return answer;
    };
    Local app(options);
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 8 && app.Shows("1.jpg"); }));
    app.window.ShowList();
    iv::FolderTiles& tiles = app.window.Tiles();
    const auto remove = [&] { SendMessageW(tiles.List(), WM_KEYDOWN, VK_DELETE, 1); };

    Choose(tiles, {1, 3});
    CHECK(tiles.SelectedAll() == Indices({1, 3}) && tiles.Selected() == 3);
    remove();
    CHECK(asked == Indices({2}) && app.window.Folders().Count() == 8); // やめたら、何も変わらない
    CHECK(tiles.SelectedAll() == Indices({1, 3}));

    answer = true;
    meanwhile = [&] {
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0); // 尋ねている間は、終了しない
        app.window.RemoveFolder(0); // 並びが変わっても、選んだものだけを外す
    };
    remove();
    meanwhile = [] {};
    CHECK(IsWindow(app.window.Handle()) && Names(app.window) == L"3 5 6 7 8 ");
    CHECK(tiles.SelectedAll() == Indices({1})); // 最後に外した位置
    CHECK(std::filesystem::exists(album.Path(2) + L"\\1.jpg") && std::filesystem::exists(album.Path(4) + L"\\1.jpg"));

    remove(); // 1件なら尋ねない
    CHECK(asked.size() == 2 && Names(app.window) == L"3 6 7 8 ");
    Choose(tiles, {});
    remove(); // 何も選んでいなければ、何もしない
    CHECK(asked.size() == 2 && app.window.Folders().Count() == 4);

    SendWithControl(tiles.List(), 'A');
    CHECK(tiles.SelectedAll() == Indices({0, 1, 2, 3}));
    remove();
    CHECK(asked.back() == 4 && app.window.Folders().Count() == 0);
    CHECK(app.Until([&] { return IsWindowVisible(app.window.View().Handle()) && app.window.Preload().UsedBytes() == 0; }));
}

TEST(RemovalIsConfirmedOnScreen)
{
    const Album album(3);
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.Shows("1.jpg"); }));
    app.window.ShowList();
    const HWND list = app.window.Tiles().List();
    const auto answer = [&](WPARAM button) {
        Choose(app.window.Tiles(), {0, 2});
        UseDialog([&] { SendMessageW(list, WM_KEYDOWN, VK_DELETE, 1); }, [&](HWND dialog) { PostMessageW(dialog, TDM_CLICK_BUTTON, button, 0); });
    };
    answer(IDCANCEL);
    CHECK_EQ(app.window.Folders().Count(), 3u);
    answer(IDOK);
    CHECK(Names(app.window) == L"2 ");
}

TEST(GroupsAreReordered)
{
    const Album album(8);
    Local app;
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 8 && app.Shows("1.jpg"); }));
    app.window.ShowList();
    iv::FolderTiles& tiles = app.window.Tiles();
    RECT client{};
    GetClientRect(tiles.Handle(), &client);
    const int width = client.right / 4, height = client.bottom / 4;
    Choose(tiles, {3, 0});
    Drag(tiles, 0, {2 * width + width / 4, height / 2}); // 3番目の左側へ
    CHECK(Names(app.window) == L"2 1 4 3 5 6 7 8 ");
    CHECK(tiles.SelectedAll() == Indices({1, 2}) && tiles.Selected() == 1);
    Drag(tiles, 2, {2 * width + width / 4, height / 2}); // 自分たちの間なら、動かない
    CHECK(Names(app.window) == L"2 1 4 3 5 6 7 8 ");
    Drag(tiles, 5, {width / 4, height / 2}); // 選んでいないタイルをつかんだら、それだけを動かす
    CHECK(Names(app.window) == L"6 2 1 4 3 5 7 8 " && tiles.SelectedAll() == Indices({0}));

    const auto alt = [&](WPARAM key) { app.window.PreTranslate({tiles.List(), WM_SYSKEYDOWN, key, 1 << 29}); };
    Choose(tiles, {0, 1});
    alt(VK_LEFT); // 端では動かない
    alt(VK_UP);
    CHECK(Names(app.window) == L"6 2 1 4 3 5 7 8 ");
    alt(VK_RIGHT);
    CHECK(Names(app.window) == L"1 6 2 4 3 5 7 8 " && tiles.SelectedAll() == Indices({1, 2}));
    alt(VK_DOWN);
    CHECK(Names(app.window) == L"1 4 3 5 7 6 2 8 ");
    alt(VK_UP);
    alt(VK_LEFT);
    CHECK(Names(app.window) == L"6 2 1 4 3 5 7 8 " && tiles.SelectedAll() == Indices({0, 1}));
    Choose(tiles, {0, 2, 7});
    alt(VK_LEFT); // 離れていたら、1か所に集まる
    CHECK(Names(app.window) == L"6 1 8 2 4 3 5 7 " && tiles.SelectedAll() == Indices({0, 1, 2}));
}

// 多くを選んだままの並べ替えで、UI スレッドを長く占有しない。リストは、選ぶたびに1件の中身を尋ねてくる
TEST(MovingManyTilesDoesNotDescribeEachTile)
{
    Local app;
    int described = 0;
    size_t landed = 0;
    iv::FolderTiles tiles(app.window.Handle(), {
        [&described](size_t index) { ++described; iv::FolderTiles::Tile tile; tile.name = std::to_wstring(index); return tile; },
        [](size_t) {}, [](const std::vector<size_t>&) {}, [](size_t) {},
        [&landed](const std::vector<size_t>&, size_t before) -> std::optional<size_t> { return landed = before; },
        [] {}, [](size_t) { return std::wstring(); }, [] { return true; }, [](size_t index) { return static_cast<uint64_t>(index); },
    });
    SetWindowPos(tiles.Handle(), nullptr, 0, 0, 800, 600, SWP_NOZORDER | SWP_NOACTIVATE);
    tiles.Reset(400, 0);
    std::vector<int> chosen(200);
    std::iota(chosen.begin(), chosen.end(), 100);
    Choose(tiles, chosen);
    described = 0;
    tiles.MoveSelected(VK_LEFT);
    CHECK_EQ(landed, 99u);
    const std::vector<size_t> selected = tiles.SelectedAll();
    CHECK(selected.size() == 200 && selected.front() == 99 && selected.back() == 298);
    CHECK(described < 50); // 見えている分だけ
}

TEST(SelectionSurvivesBackgroundChanges)
{
    const Album album(8);
    Local app;
    app.window.OpenFolders({album.Path(1), album.Path(2), album.Path(3)});
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.window.Settled(); }));
    app.window.OpenFolder(album.root.Path().wstring());
    app.window.ShowList(); // 残りは、一覧を見ている間に加わる
    iv::FolderTiles& tiles = app.window.Tiles();
    Choose(tiles, {2, 0});
    CHECK_EQ(app.window.Folders().Count(), 3u);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 8 && app.window.Settled(); }));
    CHECK(tiles.SelectedAll() == Indices({0, 2}) && tiles.Selected() == 0);

    Drag(tiles, 0, {1, 1}, false); // 取り消し
    app.window.Tiles().CancelDrag();
    app.window.PreTranslate({tiles.List(), WM_SYSKEYDOWN, VK_RIGHT, 1 << 29}); // 2 と 4 の間ではなく、4 の後ろへ集まる
    CHECK(Names(app.window) == L"2 4 1 3 5 6 7 8 ");
    app.window.SetOrder(iv::FolderOrder::Newest);
    std::wstring chosen;
    const auto names = [&] {
        chosen.clear();
        std::vector<char> found;
        for (const size_t index : tiles.SelectedAll()) found.push_back(app.window.Folders().At(index).path.back());
        std::ranges::sort(found);
        for (const char name : found) chosen += static_cast<wchar_t>(name);
        return chosen;
    };
    CHECK(names() == L"13"); // 並べ替えても、同じフォルダーを選んだまま
    app.window.SetOrder(iv::FolderOrder::Manual);
    CHECK(names() == L"13");
}

TEST(ReloadCoversSelectedFolders)
{
    const Album album(4);
    const auto reads = std::make_shared<std::array<std::atomic<int>, 5>>();
    iv::MainWindow::Options options;
    options.readFolder = [reads](const std::wstring& path, const std::stop_token& stop) {
        if (path.back() >= L'1' && path.back() <= L'4' && path[path.size() - 2] == L'\\') ++(*reads)[static_cast<size_t>(path.back() - L'0')];
        return iv::ReadFolder(path, stop);
    };
    Local app(options);
    app.window.OpenFolders({album.Path(1), album.Path(2), album.Path(3), album.Path(4)});
    CHECK(app.Until([&] { return app.window.Folders().Count() == 4 && app.window.Settled(); }));
    app.window.ShowList();
    const int before[] = {0, (*reads)[1], (*reads)[2], (*reads)[3], (*reads)[4]};
    Choose(app.window.Tiles(), {1, 3});
    app.window.PreTranslate({app.window.Tiles().List(), WM_KEYDOWN, VK_F5, 1});
    CHECK(app.Until([&] { return (*reads)[2] == before[2] + 1 && (*reads)[4] == before[4] + 1 && app.window.Settled(); }));
    CHECK((*reads)[1] == before[1] && (*reads)[3] == before[3]);
    CHECK(app.window.Tiles().SelectedAll() == Indices({1, 3}));
}

TEST(AllocationFailureWithGroupsIsRecovered)
{
    const Album album(6);
    iv::MainWindow::Options options;
    options.confirmRemove = [](HWND, size_t) { return true; };
    Local app(options);
    iv::FolderTiles& tiles = app.window.Tiles();
    int injected = 0;
    const auto inject = [&](int failure, const auto& action) {
        g_allocationsUntilFailure = failure;
        action();
        injected += g_allocationsUntilFailure < 0;
        g_allocationsUntilFailure = -1;
    };
    const auto consistent = [&] {
        return static_cast<size_t>(ListView_GetItemCount(tiles.List())) == app.window.Folders().Count() && app.window.Folders().ManualOrder().size() == app.window.Folders().Count();
    };
    for (int i = 0; i < 40; ++i) {
        app.window.OpenFolder(album.root.Path().wstring());
        CHECK(app.Until([&] { return app.window.Folders().Count() == 6 && !app.window.ListShown() && app.window.Settled(); }));
        app.window.ShowList();
        Choose(tiles, {0, 2, 3});
        inject(i, [&] { app.window.PreTranslate({tiles.List(), WM_SYSKEYDOWN, VK_DOWN, 1 << 29}); });
        CHECK(app.window.Folders().Count() == 6 && consistent());
        Choose(tiles, {1, 2, 4});
        inject(i, [&] { SendMessageW(tiles.List(), WM_KEYDOWN, VK_DELETE, 1); });
        CHECK(app.window.Folders().Count() == 3 || app.window.Folders().Count() == 6); // 一部だけ外れることはない
        CHECK(app.Until([&] { return consistent() && app.window.Settled(); }));
        if (app.window.Folders().Count() == 6) {
            Choose(tiles, {1, 2, 4});
            SendMessageW(tiles.List(), WM_KEYDOWN, VK_DELETE, 1);
        }
        CHECK(app.window.Folders().Count() == 3 && consistent());
    }
    CHECK(injected > 20);
}

namespace {

HWND VisibleMenu(DWORD process)
{
    for (HWND menu = nullptr; (menu = FindWindowExW(nullptr, menu, L"#32768", nullptr)) != nullptr;) {
        DWORD id = 0;
        GetWindowThreadProcessId(menu, &id);
        if (id == process && IsWindowVisible(menu)) return menu;
    }
    return nullptr;
}

// 右クリックメニューを開き、項目の文字を返して閉じる。使えない項目は括弧で囲む
std::vector<std::wstring> MenuItems(iv::MainWindow& window, const std::function<void()>& open)
{
    std::vector<std::wstring> items;
    std::atomic<bool> done = false;
    std::thread user([&] {
        HWND menu = nullptr;
        if (!CHECK(WaitUntil([&] { return (menu = VisibleMenu(GetCurrentProcessId())) != nullptr; }))) {
            done = true;
            return;
        }
        const auto handle = reinterpret_cast<HMENU>(SendMessageW(menu, MN_GETHMENU, 0, 0));
        for (int i = 0; i < GetMenuItemCount(handle); ++i) {
            wchar_t text[100]{};
            if (GetMenuStringW(handle, static_cast<UINT>(i), text, 100, MF_BYPOSITION) == 0) continue; // 区切り線
            const bool gray = (GetMenuState(handle, static_cast<UINT>(i), MF_BYPOSITION) & 0xFF & MF_GRAYED) != 0; // 上位は、サブメニューの項目数
            std::wstring name(text);
            if (const size_t key = name.find(L"(&"); key != std::wstring::npos) name.erase(key, 4);
            items.push_back(gray ? L"(" + name + L")" : name);
        }
        SendMessageW(window.Handle(), WM_CANCELMODE, 0, 0); // 届くのを待つ。残ると、次に開くメニューを閉じてしまう
        CHECK(WaitUntil([&] { return !IsWindow(menu) || !IsWindowVisible(menu); }));
        done = true;
    });
    open();
    while (!done) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        std::this_thread::yield();
    }
    user.join();
    return items;
}
std::vector<std::wstring> MenuItems(iv::MainWindow& window, HWND from, LPARAM position)
{
    return MenuItems(window, [&] { SendMessageW(from, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(from), position); });
}
// マウスの右ボタンで開く
std::vector<std::wstring> MenuItemsByClick(iv::MainWindow& window, HWND target, POINT at)
{
    return MenuItems(window, [&] {
        PostMessageW(target, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(at.x, at.y));
        PostMessageW(target, WM_RBUTTONUP, 0, MAKELPARAM(at.x, at.y));
    });
}
// Shift+F10 で開く
std::vector<std::wstring> MenuItemsByKey(iv::MainWindow& window, HWND focus)
{
    return MenuItems(window, [&] {
        BYTE keys[256]{}, shift[256]{};
        GetKeyboardState(keys);
        std::copy(std::begin(keys), std::end(keys), shift);
        shift[VK_SHIFT] = 0x80;
        SetKeyboardState(shift);
        const MSG key{focus, WM_SYSKEYDOWN, VK_F10, 1};
        if (!window.PreTranslate(key)) DispatchMessageW(&key);
        SetKeyboardState(keys);
    });
}

using Lines = std::vector<std::wstring>;

} // namespace

TEST(ViewMenuFollowsState)
{
    const Album album(2);
    Local app;
    const HWND view = app.window.View().Handle();
    CHECK(MenuItems(app.window, view, -1) == Lines({L"フォルダーを開く...", L"評価から追加...", L"並べ替え", L"(絞り込み...\tCtrl+F)", L"(すべて再読み込み\tCtrl+F5)", L"(すべて最初のページに戻す...)", L"(評価をCSVに出力...)", L"全画面\tF11", L"設定...\tCtrl+,"})); // 登録がない
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 2 && app.Shows("1.jpg"); }));
    CHECK(MenuItemsByKey(app.window, view) ==
          Lines({L"(前のページ\t←)", L"次のページ\t→", L"(先頭のページ\tHome)", L"末尾のページ\tEnd", L"(前のフォルダー\t↑)", L"次のフォルダー\t↓",
                 L"拡大\tCtrl+ホイール", L"(縮小\tCtrl+ホイール)", L"小さい画像を引き伸ばす", L"評価", L"削除の印\tDelete", L"(印を付けた画像を削除...)", L"(削除の印をすべて外す...)", L"再読み込み\tF5", L"全画面\tF11", L"一覧に戻る\tEsc", L"設定...\tCtrl+,"}));
    const auto command = [&](int id) { SendMessageW(app.window.Handle(), WM_COMMAND, static_cast<WPARAM>(id), 0); };
    command(IDC_LAST);
    CHECK(app.Until([&] { return app.Shows("3.jpg"); }));
    command(IDC_NEXT_FOLDER);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\2") && app.Shows("1.jpg"); }));
    command(IDC_NEXT_FOLDER); // 端では動かない
    command(IDC_LAST);
    CHECK(app.Until([&] { return app.Shows("4.jpg"); }));
    app.window.View().ZoomBy(1);
    command(IDC_FULLSCREEN);
    const Lines items = MenuItemsByClick(app.window, view, {10, 10});
    command(IDC_FULLSCREEN);
    CHECK(items == Lines({L"前のページ\t←", L"(次のページ\t→)", L"先頭のページ\tHome", L"(末尾のページ\tEnd)", L"前のフォルダー\t↑", L"(次のフォルダー\t↓)",
                          L"拡大\tCtrl+ホイール", L"縮小\tCtrl+ホイール", L"小さい画像を引き伸ばす", L"評価", L"削除の印\tDelete", L"(印を付けた画像を削除...)", L"(削除の印をすべて外す...)", L"再読み込み\tF5", L"全画面を解除\tF11", L"一覧に戻る\tEsc", L"設定...\tCtrl+,"}));
    command(IDC_FIRST);
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    command(IDC_PREVIOUS_FOLDER);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\1"); }));
}

TEST(TileMenuCoversSelection)
{
    const Album album(6);
    iv::MainWindow::Options options;
    options.confirmRemove = [](HWND, size_t) { return true; };
    Local app(options);
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == 6 && app.Shows("1.jpg"); }));
    app.window.ShowList();
    iv::FolderTiles& tiles = app.window.Tiles();
    const auto at = [&](size_t index) {
        const RECT cell = tiles.CellRect(index);
        return POINT{(cell.left + cell.right) / 2, (cell.top + cell.bottom) / 2};
    };
    const Lines one{L"開く\tEnter", L"評価", L"最初のページに戻す", L"(印を付けた画像を削除...)", L"(削除の印をすべて外す...)", L"再読み込み\tF5", L"一覧から外す\tDelete"}, several{L"(開く\tEnter)", L"評価", L"最初のページに戻す", L"(印を付けた画像を削除...)", L"(削除の印をすべて外す...)", L"再読み込み\tF5", L"一覧から外す\tDelete"},
        blank{L"フォルダーを開く...", L"評価から追加...", L"並べ替え", L"絞り込み...\tCtrl+F", L"すべて再読み込み\tCtrl+F5", L"すべて最初のページに戻す...", L"(評価をCSVに出力...)", L"全画面\tF11", L"設定...\tCtrl+,"};
    Choose(tiles, {1, 2});
    CHECK(MenuItemsByClick(app.window, tiles.List(), at(1)) == several);
    CHECK(tiles.SelectedAll() == Indices({1, 2})); // 選択中のタイルなら、すべてが対象
    CHECK(MenuItemsByKey(app.window, tiles.List()) == several);
    CHECK(MenuItemsByClick(app.window, tiles.List(), at(4)) == one);
    CHECK(tiles.SelectedAll() == Indices({4})); // 選んでいなければ、それだけを選ぶ
    const RECT last = tiles.CellRect(5);
    CHECK(MenuItemsByClick(app.window, tiles.List(), {(3 * last.right - last.left) / 2, (last.top + last.bottom) / 2}) == blank); // 最後のタイルの右隣
    Choose(tiles, {});
    CHECK(MenuItems(app.window, tiles.List(), -1) == blank);

    Choose(tiles, {1, 2});
    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_REMOVE_TILES, 0);
    CHECK(Names(app.window) == L"1 4 5 6 ");
    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_OPEN_TILE, 0);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\4") && app.Shows("1.jpg"); }));
    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_REMOVE_TILES, 0); // 閲覧中は、一覧の選択に触れない
    CHECK_EQ(app.window.Folders().Count(), 4u);
}

TEST(ContextMenuWorksByKeyboard)
{
    const TempFolder data;
    const Album album(2);
    const App app(IV_APP_PATH, data);
    app.Drop(album.root.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
    PostMessageW(app.View(), WM_CONTEXTMENU, reinterpret_cast<WPARAM>(app.View()), -1);
    HWND menu = nullptr;
    CHECK(WaitUntil([&] { return (menu = VisibleMenu(app.ProcessId())) != nullptr; }));
    for (const WPARAM key : {VK_UP, VK_UP, VK_RETURN}) PostMessageW(app.Main(), WM_KEYDOWN, key, 1); // 下から2番目の「一覧に戻る」
    CHECK(WaitUntil([&] { return app.ListShown(); }));
    CHECK_EQ(app.Close(), 0);
}

TEST(SmallImagesAreStretchedPerFolder)
{
    const TempFolder data;
    const Album album(2); // 600x400
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    {
        Local app(options);
        iv::ImageView& view = app.window.View();
        app.window.OpenFolder(album.root.Path().wstring());
        CHECK(app.Until([&] { return app.window.Folders().Count() == 2 && app.Shows("1.jpg") && app.window.Settled(); }));
        const uint64_t used = app.window.Preload().UsedBytes();
        CHECK(!view.ZoomState().Stretch());
        CHECK(app.Until([&] { // 前の記録を読み終えるまでは、変えない
            if (!view.ZoomState().Stretch()) SendMessageW(app.window.Handle(), WM_COMMAND, IDC_STRETCH, 0);
            return view.ZoomState().Stretch();
        }));
        app.images = 0;
        CHECK(app.Until([&] { return app.images > 0 && app.window.Settled(); }));
        CHECK_EQ(app.window.Preload().UsedBytes(), used); // 先読みは増えない
        const iv::Rect place = view.ZoomState().Place({600, 400}, view.Area());
        CHECK(static_cast<uint32_t>(place.right - place.left) == view.Area().width || static_cast<uint32_t>(place.bottom - place.top) == view.Area().height);
        app.Key(VK_RIGHT);
        CHECK(app.Until([&] { return app.Shows("2.jpg") && view.ZoomState().Stretch(); }));
        app.Key(VK_DOWN);
        CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\2") && app.Shows("1.jpg"); }));
        CHECK(!view.ZoomState().Stretch()); // フォルダーごとに決める
        app.window.ShowList();
        SendMessageW(app.window.Handle(), WM_COMMAND, IDC_STRETCH, 0); // 一覧では働かない
        app.window.RemoveFolder(0);
        CHECK(app.Until([&] { return FileText(data.Path() / L"records.txt").find("\tstretch\n") != std::string::npos; }));
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    }
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 1; }));
    app.window.OpenFolder(album.Path(1)); // 一覧から外しても、再起動しても覚えている
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    CHECK(app.window.View().ZoomState().Stretch());
    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_STRETCH, 0);
    CHECK(!app.window.View().ZoomState().Stretch());
}

namespace {

// キーを押し、処理が終わるまで待つ
void Press(Local& app, WPARAM key)
{
    app.Key(key);
    app.Until([] { return true; });
}

int RatingOf(const iv::MainWindow& window, const std::wstring& path) { return window.Records().Rating(iv::PathKey(iv::ToUtf8(path))); }

iv::RatingSet Ratings(std::initializer_list<int> ratings)
{
    iv::RatingSet set;
    for (const int rating : ratings) set.Add(rating);
    return set;
}

iv::FolderFilter Rated(std::initializer_list<int> ratings, iv::ViewedFilter viewed = iv::ViewedFilter::Any, int days = 0) { return {Ratings(ratings), viewed, days}; }

bool FilterPressed(const iv::MainWindow& window)
{
    const HWND bar = FindWindowExW(window.Handle(), nullptr, L"ImageViewerBar", nullptr), toolbar = FindWindowExW(bar, nullptr, TOOLBARCLASSNAMEW, nullptr);
    return SendMessageW(toolbar, TB_ISBUTTONCHECKED, IDC_FILTER, 0) != 0;
}

// 見えているタイルの名前。リストの件数とも合っていること
std::wstring ShownNames(iv::MainWindow& window)
{
    std::wstring names;
    CHECK_EQ(static_cast<size_t>(ListView_GetItemCount(window.Tiles().List())), window.Folders().Shown());
    for (size_t i = 0; i < window.Folders().Shown(); ++i) {
        const std::wstring path = iv::ToWide(window.Folders().At(i).path);
        names += path.substr(path.rfind(L'\\') + 1) + L" ";
    }
    return names;
}

std::wstring TileText(iv::MainWindow& window, int index)
{
    wchar_t text[600]{};
    ListView_GetItemText(window.Tiles().List(), index, 0, text, 600);
    return text;
}

std::wstring Title(const iv::MainWindow& window)
{
    wchar_t text[600]{};
    GetWindowTextW(window.Handle(), text, 600);
    return text;
}

// 1〜count のフォルダーを開いて、一覧を出す
void ListFolders(Local& app, const Album& album, size_t count)
{
    app.window.OpenFolder(album.root.Path().wstring());
    CHECK(app.Until([&] { return app.window.Folders().Count() == count && app.Shows("1.jpg") && app.window.Settled(); }));
    app.window.ShowList();
}

} // namespace

TEST(RatingsAreShownAndSaved)
{
    const TempFolder data;
    const Album album(4);
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    {
        Local app(options);
        ListFolders(app, album, 4);
        iv::FolderTiles& tiles = app.window.Tiles();
        Choose(tiles, {});
        Press(app, '5'); // 何も選んでいなければ、何もしない
        CHECK_EQ(app.window.Records().Rated().size(), 0u);
        Choose(tiles, {1, 2});
        CHECK(app.Until([&] { // 前の記録を読み終えるまでは、変えない
            Press(app, '3');
            return RatingOf(app.window, album.Path(2)) == 3;
        }));
        CHECK(RatingOf(app.window, album.Path(3)) == 3 && RatingOf(app.window, album.Path(1)) == 0);
        CHECK(tiles.SelectedAll() == Indices({1, 2}));
        CHECK(app.Until([&] { return TileText(app.window, 1) == L"2 (評価3)" && TileText(app.window, 0) == L"1"; }));
        Choose(tiles, {2});
        Press(app, '0');
        CHECK(RatingOf(app.window, album.Path(3)) == 0 && TileText(app.window, 2) == L"3");
        Press(app, VK_RETURN);
        CHECK(app.Until([&] { return app.Shows("1.jpg") && Title(app.window) == L"3 - ImageViewer"; }));
        Press(app, VK_NUMPAD5);
        CHECK(RatingOf(app.window, album.Path(3)) == 5 && Title(app.window) == L"3 ★★★★★ - ImageViewer");
        SendMessageW(app.window.Handle(), WM_COMMAND, IDC_RATE_NONE + 4, 0);
        CHECK(RatingOf(app.window, album.Path(3)) == 4 && Title(app.window) == L"3 ★★★★ - ImageViewer");
        app.window.ShowList();
        app.window.RemoveFolder(1);
        CHECK(app.Until([&] {
            const std::string saved = FileText(data.Path() / L"records.txt");
            return saved.find("\trating=3\n") != std::string::npos && saved.find("\trating=4\n") != std::string::npos;
        }));
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    }
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3; }));
    CHECK(RatingOf(app.window, album.Path(2)) == 3 && RatingOf(app.window, album.Path(3)) == 4); // 一覧から外しても、再起動しても残る
}

TEST(PageKeysChangeRatingWhileViewing)
{
    const Album album(2);
    Local app;
    ListFolders(app, album, 2);
    Press(app, VK_NEXT); // 一覧では、タイルの移動に使う
    Press(app, VK_PRIOR);
    CHECK_EQ(app.window.Records().Rated().size(), 0u);
    Choose(app.window.Tiles(), {0});
    Press(app, VK_RETURN);
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    const auto rating = [&] { return RatingOf(app.window, album.Path(1)); };
    Press(app, VK_NEXT);
    CHECK(rating() == 5 && app.window.View().Note() == L"★5" && Title(app.window) == L"1 ★★★★★ - ImageViewer");
    Press(app, VK_NEXT);
    CHECK(rating() == 4 && app.window.View().Note() == L"★4");
    Press(app, VK_PRIOR);
    Press(app, VK_PRIOR);
    CHECK(rating() == 0 && app.window.View().Note() == L"評価なし");
    MSG repeated{app.window.View().Handle(), WM_KEYDOWN, VK_PRIOR, 1 | (1 << 30)}; // 押し続けている間に届くもの
    CHECK(app.window.PreTranslate(repeated) && rating() == 0);
    CHECK(app.Until([&] { return app.window.View().Note().empty(); })); // しばらくすると消える
    Press(app, VK_PRIOR);
    CHECK(rating() == 1 && app.window.View().Note() == L"★1");
    Press(app, VK_DOWN); // 次のフォルダーの評価と間違えない
    CHECK(app.window.View().Note().empty() && RatingOf(app.window, album.Path(2)) == 0);
}

TEST(EdgeButtonUnregistersViewedFolder)
{
    const Album album(4);
    std::optional<POINT> cursor;
    iv::MainWindow::Options options;
    options.cursor = [&cursor](HWND) { return cursor; };
    Local app(options);
    ListFolders(app, album, 4);
    iv::MainWindow& window = app.window;
    const HWND button = window.Unregister().Handle();
    const auto visible = [&] { return IsWindowVisible(button) != FALSE; };
    const auto toRight = [&] {
        const RECT r = WindowRect(window.Handle());
        cursor = POINT{r.right - 1, (r.top + r.bottom) / 2};
    };
    const auto press = [&](UINT message, int x) { SendMessageW(button, message, message == WM_LBUTTONUP ? 0 : MK_LBUTTON, MAKELPARAM(x, 100)); };
    const auto click = [&] {
        press(WM_LBUTTONDOWN, 5);
        press(WM_LBUTTONUP, 5);
        app.Until([] { return true; });
    };
    const auto viewing = [&](const wchar_t* name) { return app.Shows("1.jpg") && Title(window) == std::wstring(name) + L" - ImageViewer"; };
    const auto waitForClick = [&] { // ダブルクリックとみなす間は、受け付けない
        const ULONGLONG begin = GetTickCount64();
        CHECK(app.Until([&] { return GetTickCount64() - begin > GetDoubleClickTime(); }));
    };

    window.OpenFolder(album.Path(3));
    CHECK(app.Until([&] { return viewing(L"3"); }));
    toRight();
    SendMessageW(window.Handle(), WM_COMMAND, IDC_UNREGISTER, 0); // 全画面でなければ、働かない
    CHECK(window.Folders().Count() == 4 && !visible());
    SendMessageW(window.Handle(), WM_COMMAND, IDC_FULLSCREEN, 0);
    CHECK(!visible());
    toRight();
    CHECK(app.Until(visible));
    RECT client{};
    GetClientRect(window.Handle(), &client);
    const RECT place = WindowRect(button);
    CHECK(place.right - place.left == iv::ScaleForDpi(72, GetDpiForWindow(window.Handle())) && place.bottom - place.top == client.bottom);
    CHECK(WindowRect(window.View().Handle()).right == place.right); // 画像の大きさは変えない

    press(WM_LBUTTONDOWN, 5);
    press(WM_MOUSEMOVE, -5);
    cursor.reset();
    press(WM_LBUTTONUP, -5); // 外へ動かして離すと、取り消す
    app.Until([] { return true; });
    CHECK(window.Folders().Count() == 4 && viewing(L"3"));
    CHECK(app.Until([&] { return !visible(); })); // 離れると隠れる

    toRight();
    CHECK(app.Until(visible));
    click();
    click(); // ダブルクリックしても、1つだけ外す
    CHECK(app.Until([&] { return viewing(L"4"); }));
    CHECK(window.Folders().Count() == 3 && window.Unregister().Pressed() == false);
    waitForClick();
    click(); // 最後のフォルダーなら、前へ
    CHECK(app.Until([&] { return viewing(L"2"); }));
    CHECK(GetWindowLongPtrW(window.Handle(), GWL_STYLE) & WS_POPUP); // 全画面のまま
    waitForClick();
    click();
    CHECK(app.Until([&] { return viewing(L"1") && window.Folders().Count() == 1; }));
    waitForClick();
    click(); // 残りがなければ、全画面を解除して一覧へ
    CHECK(app.Until([&] { return window.ListShown() && window.Folders().Count() == 0; }));
    CHECK(!visible() && !(GetWindowLongPtrW(window.Handle(), GWL_STYLE) & WS_POPUP));
    for (int i = 1; i <= 4; ++i) CHECK(std::filesystem::exists(album.Path(i))); // 元のフォルダーは残す
}

TEST(FilterLimitsListAndMoves)
{
    const Album album(6);
    Local app;
    ListFolders(app, album, 6);
    iv::MainWindow& window = app.window;
    iv::FolderTiles& tiles = window.Tiles();
    const auto rate = [&](const std::vector<int>& indices, WPARAM key) {
        Choose(tiles, indices);
        Press(app, key);
    };
    rate({1, 3}, '5');
    rate({4}, '2');
    Choose(tiles, {3});
    window.SetFilter(Rated({5, 2}));
    CHECK(ShownNames(window) == L"2 4 5 " && tiles.SelectedAll() == Indices({1})); // 選んでいたものが見えていれば、そのまま
    CHECK(NoticeLine(window) == L"絞り込み中: ★5、★2" && NoticeButton(window, IDC_CLEAR_FILTER));

    // 並べ替えは、絞り込んでいないときだけ
    window.PreTranslate({tiles.List(), WM_SYSKEYDOWN, VK_LEFT, 1 << 29});
    CHECK(ShownNames(window) == L"2 4 5 ");
    CHECK(NoticeLine(window) == L"並べ替えは、並び順が「手動」で、絞り込んでいないときに使えます");

    // ↑/↓ は、見えているものだけを移る
    Press(app, VK_RETURN);
    CHECK(app.Until([&] { return window.State().Folder().ends_with("\\4") && app.Shows("1.jpg"); }));
    Press(app, VK_DOWN);
    CHECK(app.Until([&] { return window.State().Folder().ends_with("\\5") && app.Shows("1.jpg"); }));
    Press(app, VK_DOWN);
    CHECK(window.State().Folder().ends_with("\\5"));
    Press(app, '1'); // 閲覧中は、当てはまらなくなっても並びを変えない
    Press(app, VK_UP);
    CHECK(app.Until([&] { return window.State().Folder().ends_with("\\4") && app.Shows("1.jpg"); }));
    Press(app, VK_DOWN);
    CHECK(app.Until([&] { return window.State().Folder().ends_with("\\5") && app.Shows("1.jpg"); }));
    window.ShowList();
    CHECK(ShownNames(window) == L"2 4 " && tiles.SelectedAll() == Indices({0})); // 見えなくなったら、先頭

    rate({0}, '0'); // 一覧では、すぐに隠して次のタイルを選ぶ
    CHECK(ShownNames(window) == L"4 " && tiles.SelectedAll() == Indices({0}));
    rate({0}, '0');
    CHECK(ShownNames(window).empty() && window.Folders().Count() == 6);
    CHECK(NoticeLine(window) == L"当てはまるフォルダーがありません" && NoticeButton(window, IDC_CLEAR_FILTER));
    for (const WPARAM key : {WPARAM{VK_RETURN}, WPARAM{VK_DELETE}, WPARAM{VK_F5}, WPARAM{'3'}, WPARAM{VK_DOWN}}) Press(app, key); // 何も起きない
    CHECK(window.ListShown() && window.Folders().Count() == 6 && window.Records().Rated().size() == 1);
    SendMessageW(window.Handle(), WM_COMMAND, IDC_CLEAR_FILTER, 0);
    CHECK(ShownNames(window) == L"1 2 3 4 5 6 " && NoticeLine(window).empty());

    window.SetFilter(Rated({0, 1}));
    CHECK(ShownNames(window) == L"1 2 3 4 5 6 " && NoticeLine(window) == L"絞り込み中: ★1、なし");
    window.SetFilter(Rated({1}));
    CHECK(ShownNames(window) == L"5 ");
    window.RemoveFolder(0);
    CHECK(ShownNames(window).empty() && Names(window) == L"1 2 3 4 6 "); // 隠れているものは外れない
}

TEST(NewFolderEndsFilter)
{
    const Album album(4);
    Local app;
    app.window.OpenFolders({album.Path(1), album.Path(2)});
    CHECK(app.Until([&] { return app.window.Folders().Count() == 2 && app.Shows("1.jpg") && app.window.Settled(); }));
    Press(app, '5');
    app.window.ShowList();
    app.window.SetFilter(Rated({5}));
    CHECK(ShownNames(app.window) == L"1 ");
    app.window.OpenFolder(album.Path(3));
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.window.State().Folder().ends_with("\\3") && app.Shows("1.jpg"); }));
    app.window.ShowList();
    CHECK(ShownNames(app.window) == L"1 2 3 " && app.window.Tiles().Selected() == 2 && NoticeLine(app.window).empty());

    app.window.SetFilter(Rated({5}));
    app.window.OpenFolder(album.Path(2)); // 登録済みで、隠れているもの
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\2") && app.Shows("1.jpg"); }));
    Press(app, VK_DOWN);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\3") && app.Shows("1.jpg"); }));
    app.window.ShowList();
    CHECK(ShownNames(app.window) == L"1 2 3 ");

    app.window.RemoveFolder(0); // 評価 5 の 1
    app.window.SetFilter(Rated({5}));
    CHECK(ShownNames(app.window).empty());
    app.window.OpenFolder(album.Path(1)); // 当てはまるものなら、絞り込んだまま
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.Shows("1.jpg"); }));
    app.window.ShowList();
    CHECK(ShownNames(app.window) == L"1 ");
}

TEST(RatedFoldersAreAddedTogether)
{
    const Album album(5);
    iv::MainWindow::Options options;
    std::optional<iv::RatingSet> answer;
    iv::RatingsContext asked;
    options.viewDelay = std::chrono::milliseconds(0);
    options.confirmRemove = [](HWND, size_t) { return true; };
    options.chooseRatings = [&](HWND, const iv::RatingsContext& context) {
        asked = context;
        return answer;
    };
    iv::FilterContext filtering;
    options.chooseFilter = [&](HWND, const iv::FilterContext& context) {
        filtering.chosen = context.chosen;
        filtering.counts = context.counts;
        CHECK(context.matching(Rated({4})) == 3 && context.matching(Rated({4}, iv::ViewedFilter::Never)) == 1 && context.matching({}) == 3);
        return std::optional(Rated({4}));
    };
    Local app(options);
    ListFolders(app, album, 5);
    iv::FolderTiles& tiles = app.window.Tiles();
    Choose(tiles, {0, 2, 3});
    Press(app, '4');
    Choose(tiles, {4});
    Press(app, '1');
    Choose(tiles, {2});
    Press(app, VK_RETURN);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\3") && app.Shows("1.jpg"); }));
    Press(app, VK_RIGHT);
    CHECK(app.Until([&] { return app.Shows("2.jpg"); }));
    CHECK(app.Until([&] {
        const iv::FolderRecord* record = app.window.Records().Find(iv::PathKey(iv::ToUtf8(album.Path(3))));
        return record && record->viewedAt != 0;
    }));
    app.window.ShowList();
    Choose(tiles, {1, 2, 3, 4});
    Press(app, VK_DELETE);
    CHECK(Names(app.window) == L"1 ");

    const auto command = [&](int id) { SendMessageW(app.window.Handle(), WM_COMMAND, static_cast<WPARAM>(id), 0); };
    command(IDC_ADD_RATED); // 取り消したら、何も変わらない
    CHECK(asked.counts == (std::array<size_t, 6>{0, 1, 0, 0, 2, 0}) && Names(app.window) == L"1 "); // 登録済みの 1 は数えない
    answer = Ratings({4});
    command(IDC_ADD_RATED);
    CHECK(Names(app.window) == L"1 3 4 " && tiles.Selected() == 1);
    Press(app, VK_RETURN);
    CHECK(app.Until([&] { return app.window.State().Folder().ends_with("\\3") && app.Shows("2.jpg"); })); // 最後に見た位置から
    app.window.ShowList();
    command(IDC_FILTER);
    CHECK(filtering.counts == (std::array<size_t, 6>{0, 0, 0, 0, 3, 0}) && filtering.chosen.Empty());
    CHECK(ShownNames(app.window) == L"1 3 4 " && NoticeLine(app.window) == L"絞り込み中: ★4");
    answer = Ratings({1});
    command(IDC_ADD_RATED); // 絞り込みに当てはまらなければ、解除して見せる
    CHECK(ShownNames(app.window) == L"1 3 4 5 " && tiles.Selected() == 3 && NoticeLine(app.window).empty());
}

TEST(RatingsDialogWorksByKeyboard)
{
    const Album album(3);
    Local app;
    ListFolders(app, album, 3);
    Choose(app.window.Tiles(), {1});
    Press(app, '5');
    UseDialog(app.window, [&](HWND dialog) {
        const int thick = iv::ScaleForDpi(3, GetDpiForWindow(dialog));
        wchar_t text[100]{};
        GetDlgItemTextW(dialog, IDC_RATINGS_5, text, 100);
        CHECK(std::wstring(text) == L"★★★★★(&5) 1件");
        GetDlgItemTextW(dialog, IDC_RATINGS_NONE, text, 100);
        CHECK(std::wstring(text) == L"なし(&0) 2件");
        for (const int id : {IDC_RATINGS_5, IDC_RATINGS_4, IDC_RATINGS_3, IDC_RATINGS_2, IDC_RATINGS_1, IDC_RATINGS_NONE, IDC_FILTER_ANY, IDC_FILTER_WITHIN_DAYS, IDC_FILTER_NOT_WITHIN_DAYS, IDC_FILTER_RESET, IDOK, IDCANCEL}) {
            const HWND control = GetDlgItem(dialog, id);
            CHECK(WaitUntil([&] { return FocusOf(dialog) == control && FocusRing(dialog, control) >= thick; }));
            PostMessageW(control, WM_KEYDOWN, VK_TAB, 1);
        }
        CHECK(WaitUntil([&] { return FocusOf(dialog) == GetDlgItem(dialog, IDC_RATINGS_5); }));
        PostMessageW(GetDlgItem(dialog, IDC_RATINGS_5), WM_KEYDOWN, VK_SPACE, 1);
        PostMessageW(GetDlgItem(dialog, IDC_RATINGS_5), WM_KEYUP, VK_SPACE, 1);
        CHECK(WaitUntil([&] { return IsDlgButtonChecked(dialog, IDC_RATINGS_5) == BST_CHECKED; }));
        PostMessageW(GetDlgItem(dialog, IDC_RATINGS_5), WM_KEYDOWN, VK_RETURN, 1);
    }, IDC_FILTER);
    CHECK(ShownNames(app.window) == L"2 ");
    UseDialog(app.window, [&](HWND dialog) {
        CHECK(IsDlgButtonChecked(dialog, IDC_RATINGS_5) == BST_CHECKED); // 今の絞り込みを示す
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    }, IDC_FILTER);
    CHECK(ShownNames(app.window) == L"2 ");
    app.window.RemoveFolder(0);
    UseDialog(app.window, [&](HWND dialog) {
        CHECK(!IsWindowVisible(GetDlgItem(dialog, IDC_RATINGS_NONE)) && !Enabled(dialog, IDC_RATINGS_4) && Enabled(dialog, IDC_RATINGS_5) && !Enabled(dialog, IDOK));
        Click(dialog, IDC_RATINGS_5);
        CHECK(WaitUntil([&] { return Enabled(dialog, IDOK); }));
        Click(dialog, IDOK);
    }, IDC_ADD_RATED);
    CHECK(Names(app.window) == L"2 1 3 " && ShownNames(app.window) == L"2 ");
}

// 1〜4 を、それぞれ今日、6日前、7日前、見ていない、にする。5 は未来
TEST(FilterByLastViewedCountsLocalDays)
{
    const Album album(5);
    const TempFolder data;
    constexpr uint64_t kDay = 86'400;
    uint64_t now = iv::LocalDaysStart(iv::UtcSeconds(), 1) + kDay / 2;
    const uint64_t sixth = iv::LocalDaysStart(now, 7), seventh = sixth - 1;
    iv::MainWindow::Options options;
    options.now = [&now] { return now; };
    options.viewDelay = std::chrono::milliseconds(0);
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(0);
    std::string records;
    const auto view = [&](iv::MainWindow& window, size_t index, uint64_t at) { const_cast<iv::FolderRecords&>(window.Records()).SetViewed(iv::ToUtf8(album.Path(static_cast<int>(index))), at, "1.jpg"); };
    {
        Local app(options);
        ListFolders(app, album, 5);
        iv::MainWindow& window = app.window;
        const_cast<iv::FolderRecords&>(window.Records()).Clear();
        view(window, 1, now);
        view(window, 2, sixth);
        view(window, 3, seventh);
        view(window, 5, now + 100 * kDay);
        Choose(window.Tiles(), {0, 2});
        Press(app, '5');
        CHECK(!FilterPressed(window));

        window.SetFilter(Rated({}, iv::ViewedFilter::Within, 7));
        CHECK(ShownNames(window) == L"1 2 5 " && NoticeLine(window) == L"絞り込み中: 7日以内に見た" && FilterPressed(window));
        Choose(window.Tiles(), {1});
        Press(app, '3'); // 評価は条件にないので、隠れず、選択も動かない
        CHECK(ShownNames(window) == L"1 2 5 " && window.Tiles().SelectedAll() == Indices({1}));
        window.SetFilter(Rated({}, iv::ViewedFilter::NotWithin, 7));
        CHECK(ShownNames(window) == L"3 4 " && NoticeLine(window) == L"絞り込み中: 7日以上見ていない");
        window.SetFilter(Rated({5}, iv::ViewedFilter::NotWithin, 7));
        CHECK(ShownNames(window) == L"3 " && NoticeLine(window) == L"絞り込み中: ★5 / 7日以上見ていない");
        window.SetFilter(Rated({}, iv::ViewedFilter::Never));
        CHECK(ShownNames(window) == L"4 " && NoticeLine(window) == L"絞り込み中: 一度も見ていない");

        // 見ると当てはまらなくなるが、一覧に戻るまでは隠さない
        window.SetFilter(Rated({}, iv::ViewedFilter::NotWithin, 7));
        Choose(window.Tiles(), {0});
        Press(app, VK_RETURN);
        CHECK(app.Until([&] { return app.Shows("1.jpg") && ViewedAt(window, album.Path(3)) == now; }));
        Press(app, VK_DOWN);
        CHECK(app.Until([&] { return window.State().Folder().ends_with("\\4") && app.Shows("1.jpg") && ViewedAt(window, album.Path(4)) == now; })); // 見たことになる前に移ると、記録されない
        Press(app, VK_UP);
        CHECK(app.Until([&] { return window.State().Folder().ends_with("\\3") && app.Shows("1.jpg"); }));
        window.ShowList();
        CHECK(ShownNames(window).empty() && NoticeLine(window) == L"当てはまるフォルダーがありません");

        // 日付が変わったら、次に一覧に戻ったときに調べ直す
        window.SetFilter(Rated({}, iv::ViewedFilter::Within, 7));
        CHECK(ShownNames(window) == L"1 2 3 4 5 ");
        now += kDay;
        CHECK(ShownNames(window) == L"1 2 3 4 5 ");
        Choose(window.Tiles(), {0});
        Press(app, VK_RETURN);
        CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
        window.ShowList();
        CHECK(ShownNames(window) == L"1 3 4 5 ");
        CHECK(app.Until([&] { return window.Settled(); }));
    }
    Local again(options); // 起動のたびに解除する
    CHECK(again.Until([&] { return again.window.Folders().Count() == 5 && again.window.Settled(); }));
    CHECK(ShownNames(again.window) == L"1 2 3 4 5 " && !FilterPressed(again.window) && NoticeLine(again.window).empty());
}

TEST(ForgottenHistoryChangesFilter)
{
    const Album album(3);
    iv::MainWindow::Options options;
    options.viewDelay = std::chrono::milliseconds(0);
    options.showHistory = [&](HWND, const iv::HistoryContext& context) {
        context.remove({iv::ToUtf8(album.Path(2))});
        return std::nullopt;
    };
    Local app(options);
    ListFolders(app, album, 3);
    for (int i = 1; i <= 3; ++i) const_cast<iv::FolderRecords&>(app.window.Records()).SetViewed(iv::ToUtf8(album.Path(i)), iv::UtcSeconds(), "1.jpg");
    app.window.SetFilter(Rated({}, iv::ViewedFilter::Within, 1));
    CHECK(ShownNames(app.window) == L"1 2 3 ");
    app.window.OpenHistory();
    CHECK(ShownNames(app.window) == L"1 3 ");
}

TEST(FilterDialogSelectsLastViewedByKeyboard)
{
    const Album album(3);
    iv::MainWindow::Options options;
    options.viewDelay = std::chrono::hours(1); // 開いただけでは、見たことにしない
    Local app(options);
    ListFolders(app, album, 3);
    const uint64_t now = iv::UtcSeconds();
    const_cast<iv::FolderRecords&>(app.window.Records()).SetViewed(iv::ToUtf8(album.Path(1)), now, "1.jpg");
    const_cast<iv::FolderRecords&>(app.window.Records()).SetViewed(iv::ToUtf8(album.Path(2)), now - 20 * 86'400, "1.jpg");
    const auto text = [](HWND dialog, int id) {
        wchar_t value[200]{};
        GetDlgItemTextW(dialog, id, value, 200);
        return std::wstring(value);
    };
    const auto key = [](HWND dialog, WPARAM value) { PostMessageW(FocusOf(dialog), WM_KEYDOWN, value, 1); };
    const auto focused = [](HWND dialog, int id) { return WaitUntil([&] { return FocusOf(dialog) == GetDlgItem(dialog, id); }); };
    const auto counted = [&](HWND dialog, const std::wstring& expected) { return WaitUntil([&] { return text(dialog, IDC_FILTER_COUNT) == expected; }); };
    const auto checked = [](HWND dialog, int id) { return IsDlgButtonChecked(dialog, id) == BST_CHECKED; };
    UseDialog(app.window, [&](HWND dialog) {
        CHECK(checked(dialog, IDC_FILTER_ANY) && counted(dialog, L"当てはまるフォルダー: 3 件"));
        CHECK(text(dialog, IDC_FILTER_WITHIN) == L"7日以内に見た" && text(dialog, IDC_FILTER_NOT_WITHIN) == L"30日以上見ていない");
        for (int i = 0; i < 6; ++i) {
            CHECK(focused(dialog, IDC_RATINGS_5 - i));
            key(dialog, VK_TAB);
        }
        CHECK(focused(dialog, IDC_FILTER_ANY));
        const int thick = iv::ScaleForDpi(3, GetDpiForWindow(dialog));
        for (const auto& [id, count] : {std::pair{IDC_FILTER_WITHIN, 1}, {IDC_FILTER_NOT_WITHIN, 1}, {IDC_FILTER_NEVER, 1}}) {
            key(dialog, VK_DOWN);
            CHECK(focused(dialog, id) && WaitUntil([&] { return checked(dialog, id) && FocusRing(dialog, GetDlgItem(dialog, id)) >= thick; }));
            CHECK(counted(dialog, L"当てはまるフォルダー: " + std::to_wstring(count) + L" 件"));
        }
        key(dialog, VK_TAB);
        CHECK(focused(dialog, IDC_FILTER_WITHIN_DAYS));
        const HWND days = GetDlgItem(dialog, IDC_FILTER_WITHIN_DAYS);
        for (const wchar_t digit : {L'2', L'5'}) PostMessageW(days, WM_CHAR, digit, 1); // 欄に入ると全部を選んでいるので、置き換わる
        CHECK(WaitUntil([&] { return text(dialog, IDC_FILTER_WITHIN) == L"25日以内に見た" && checked(dialog, IDC_FILTER_WITHIN); }));
        CHECK(counted(dialog, L"当てはまるフォルダー: 2 件"));
        for (const wchar_t* wrong : {L"0", L"", L"3651"}) {
            SetDlgItemTextW(dialog, IDC_FILTER_WITHIN_DAYS, wrong);
            CHECK(counted(dialog, L"日数は、1〜3650 の数字で入れてください") && !Enabled(dialog, IDOK));
        }
        key(dialog, VK_RETURN); // 閉じない
        key(dialog, VK_TAB);
        CHECK(focused(dialog, IDC_FILTER_NOT_WITHIN_DAYS));
        SetDlgItemTextW(dialog, IDC_FILTER_WITHIN_DAYS, L"3650");
        CHECK(counted(dialog, L"当てはまるフォルダー: 2 件") && Enabled(dialog, IDOK));
        SetDlgItemTextW(dialog, IDC_FILTER_WITHIN_DAYS, L"21");
        CHECK(counted(dialog, L"当てはまるフォルダー: 2 件"));
        key(dialog, VK_RETURN);
    }, IDC_FILTER);
    CHECK(ShownNames(app.window) == L"1 2 " && NoticeLine(app.window) == L"絞り込み中: 21日以内に見た" && FilterPressed(app.window));

    UseDialog(app.window, [&](HWND dialog) { // 今の条件を示す
        CHECK(checked(dialog, IDC_FILTER_WITHIN) && text(dialog, IDC_FILTER_WITHIN_DAYS) == L"21" && text(dialog, IDC_FILTER_NOT_WITHIN_DAYS) == L"30");
        Click(dialog, IDC_FILTER_RESET);
        CHECK(WaitUntil([&] { return checked(dialog, IDC_FILTER_ANY) && text(dialog, IDC_FILTER_WITHIN_DAYS) == L"7"; }) && counted(dialog, L"当てはまるフォルダー: 3 件"));
        Click(dialog, IDOK);
    }, IDC_FILTER);
    CHECK(ShownNames(app.window) == L"1 2 3 " && !FilterPressed(app.window));
}

TEST(ControlFOpensFilterOnlyInList)
{
    const Album album(2);
    int opened = 0;
    iv::MainWindow::Options options;
    options.chooseFilter = [&](HWND, const iv::FilterContext&) {
        ++opened;
        return std::nullopt;
    };
    Local app(options);
    const auto press = [&](HWND target, bool repeated = false) {
        BYTE keys[256]{}, control[256]{};
        GetKeyboardState(keys);
        std::copy(std::begin(keys), std::end(keys), control);
        control[VK_CONTROL] = 0x80;
        SetKeyboardState(control);
        const bool handled = app.window.PreTranslate({target, WM_KEYDOWN, 'F', repeated ? 1 | 1 << 30 : 1});
        SetKeyboardState(keys);
        return handled;
    };
    CHECK(press(app.window.Tiles().List()) && opened == 0); // フォルダーがない
    ListFolders(app, album, 2);
    CHECK(press(app.window.Tiles().List()) && opened == 1);
    CHECK(press(app.window.Tiles().List(), true) && opened == 1);
    Press(app, VK_RETURN);
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    CHECK(!press(app.window.View().Handle()) && opened == 1);
}

TEST(AllocationFailureInFilterIsRecovered)
{
    const Album album(4);
    Local app;
    ListFolders(app, album, 4);
    iv::FolderTiles& tiles = app.window.Tiles();
    int injected = 0;
    const auto failing = [&](int after, int command) {
        g_allocationsUntilFailure = after;
        SendMessageW(app.window.Handle(), WM_COMMAND, static_cast<WPARAM>(command), 0);
        injected += g_allocationsUntilFailure < 0;
        g_allocationsUntilFailure = -1;
    };
    for (int i = 0; i < 40; ++i) {
        app.window.SetFilter({});
        CHECK(app.Until([&] { return ShownNames(app.window) == L"1 2 3 4 "; }));
        Choose(tiles, {0, 1});
        Press(app, '0');
        app.window.SetFilter(Rated({0}));
        Choose(tiles, {0, 1});
        failing(i, IDC_RATE_5); // 評価を付けて隠す途中で止まる
        CHECK(app.Until([&] {
            const size_t shown = 4 - app.window.Records().Rated().size();
            return app.window.Folders().Shown() == shown && static_cast<size_t>(ListView_GetItemCount(tiles.List())) == shown;
        }));
        failing(i, IDC_CLEAR_FILTER);
        CHECK(app.Until([&] { return static_cast<size_t>(ListView_GetItemCount(tiles.List())) == app.window.Folders().Shown(); }));
        CHECK_EQ(app.window.Folders().Count(), 4u);
    }
    CHECK(injected > 20);
}

TEST(RatingsAreExported)
{
    const Album album(3);
    const TempFolder out;
    const auto file = out.Path() / L"評価.csv";
    iv::MainWindow::Options options;
    std::optional<std::wstring> path;
    std::atomic<bool> hang = false;
    std::atomic<int> written = 0;
    options.pickCsvFile = [&](HWND) { return path; };
    options.exportFile = [&](const std::wstring& target, std::string_view text, const std::stop_token& stop) {
        CHECK(WaitUntil([&] { return !hang || stop.stop_requested(); }));
        const DWORD code = iv::ExportTextFile(target, text, stop);
        ++written;
        return code;
    };
    Local app(options);
    ListFolders(app, album, 3);
    iv::MainWindow& window = app.window;
    const auto command = [&](int id) { SendMessageW(window.Handle(), WM_COMMAND, static_cast<WPARAM>(id), 0); };
    Choose(window.Tiles(), {1});
    Press(app, '5');
    Choose(window.Tiles(), {0});
    Press(app, '2');
    window.RemoveFolder(1); // 一覧にないものも含む
    command(IDC_EXPORT_RATINGS); // 取り消した
    CHECK(app.Until([&] { return window.Settled(); }));
    CHECK(written == 0 && NoticeLine(window).empty());
    path = file.wstring();
    command(IDC_EXPORT_RATINGS);
    CHECK(app.Until([&] { return NoticeLine(window) == L"2件の評価を書き出しました"; }));
    const std::string expected = "\xEF\xBB\xBFパス,評価\r\n" + iv::ToUtf8(album.Path(1)) + ",2\r\n" + iv::ToUtf8(album.Path(2)) + ",5\r\n";
    CHECK_EQ(FileText(file), expected);

    Choose(window.Tiles(), {0});
    Press(app, '0');
    {
        const iv::UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        command(IDC_EXPORT_RATINGS);
        CHECK(app.Until([&] { return NoticeLine(window).starts_with(L"評価を書き出せません。"); }));
    }
    CHECK_EQ(FileText(file), expected);
    hang = true; // 保存先が応答しない
    command(IDC_EXPORT_RATINGS);
    CHECK(app.Until([&] { return NoticeLine(window) == L"評価を書き出し中" && NoticeButton(window, IDC_CANCEL_LOADING); }));
    command(IDC_CANCEL_LOADING);
    CHECK(NoticeLine(window).empty());
    CHECK(app.Until([&] { return written == 3; }));
    CHECK_EQ(FileText(file), expected);
    hang = false;
    command(IDC_EXPORT_RATINGS);
    CHECK(app.Until([&] { return NoticeLine(window) == L"1件の評価を書き出しました"; }));
    CHECK(std::distance(std::filesystem::directory_iterator(out.Path()), std::filesystem::directory_iterator()) == 1);
}

TEST(FoldersReturnToFirstPage)
{
    const TempFolder data;
    const Album album(4);
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    options.viewDelay = std::chrono::milliseconds(0);
    std::vector<std::pair<size_t, size_t>> asked;
    bool answer = false;
    std::function<void()> meanwhile = [] {};
    options.confirmReset = [&](HWND, size_t count, size_t hidden) {
        asked.emplace_back(count, hidden);
        meanwhile();
        return answer;
    };
    Local app(options);
    iv::MainWindow& window = app.window;
    ListFolders(app, album, 4);
    const auto command = [&](int id) { SendMessageW(window.Handle(), WM_COMMAND, static_cast<WPARAM>(id), 0); };
    const auto position = [&](int number) { return window.Folders().At(*window.Folders().Find(iv::ToUtf8(album.Path(number)))).lastViewed; };
    const auto representative = [&](int number) { return window.Folders().Representative(*window.Folders().Find(iv::ToUtf8(album.Path(number)))); };
    const auto view = [&] { // どのフォルダーも、2ページ目まで見る
        for (int i = 0; i < 4; ++i) {
            Choose(window.Tiles(), {i});
            Press(app, VK_RETURN);
            CHECK(app.Until([&] { return window.State().CurrentScreen() == iv::Screen::Page; }));
            Press(app, VK_HOME);
            Press(app, VK_RIGHT);
            CHECK(app.Until([&] { return app.Shows("2.jpg") && ViewedAt(window, iv::ToWide(window.State().Folder())) != 0; }));
            window.ShowList();
        }
    };
    CHECK(app.Until([&] { return FileText(data.Path() / L"folders.txt").find("\\\\4") != std::string::npos; })); // 前の記録を読み終えた
    view();
    CHECK(position(1) == "2.jpg" && representative(4) == 1);
    Choose(window.Tiles(), {0, 2});
    command(IDC_RESET_TILES); // 選んだものは、尋ねずに戻す
    CHECK(asked.empty() && position(1).empty() && position(3).empty() && position(2) == "2.jpg" && representative(1) == 0 && representative(2) == 1);
    const uint64_t viewed = ViewedAt(window, album.Path(1));
    CHECK(viewed != 0 && window.Tiles().SelectedAll() == Indices({0, 2}));

    Choose(window.Tiles(), {1});
    Press(app, '5');
    window.SetFilter(Rated({5}));
    command(IDC_RESET_ALL);
    CHECK((asked.back() == std::pair<size_t, size_t>(4, 3)) && position(2) == "2.jpg"); // 取り消したら、何も変わらない
    answer = true;
    meanwhile = [&] { window.RemoveFolder(0); }; // 尋ねている間に減っても、残りを戻す
    command(IDC_RESET_ALL);
    CHECK(window.Folders().Count() == 3 && position(4).empty() && representative(4) == 0); // 隠れているものも戻す
    window.SetFilter({});
    CHECK(app.Until([&] { return window.Settled() && window.FindThumbnail(2) != nullptr; }));
    CHECK(app.Until([&] { return FileText(data.Path() / L"folders.txt").find("2.jpg") == std::string::npos; }));
    Choose(window.Tiles(), {2});
    Press(app, VK_RETURN);
    CHECK(app.Until([&] { return window.State().Folder().ends_with("\\4") && app.Shows("1.jpg"); }));
}

TEST(ResetIsConfirmedOnScreen)
{
    const Album album(3);
    Local app;
    ListFolders(app, album, 3);
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    const auto position = [&] { return app.window.Folders().At(0).lastViewed; };
    app.window.ShowList();
    CHECK_EQ(position(), "1.jpg");
    const auto answer = [&](WPARAM button) {
        UseDialog(app.window, [&](HWND dialog) { PostMessageW(dialog, TDM_CLICK_BUTTON, button, 0); }, IDC_RESET_ALL);
    };
    answer(IDCANCEL);
    CHECK_EQ(position(), "1.jpg");
    answer(IDOK);
    CHECK(position().empty());
}

namespace {

// 確かめ方と消し方は本物のまま、利用者のごみ箱には入れない
iv::DeletionPlan PlanWithoutRecycling(const std::wstring& folder, const std::vector<iv::FileMark>& marks, const std::stop_token& stop)
{
    iv::DeletionPlan plan = iv::PlanDeletion(folder, marks, stop);
    plan.method = iv::DeleteMethod::Permanent;
    return plan;
}

size_t MarkCount(const iv::MainWindow& window, const std::wstring& path) { return window.Records().Marks(iv::PathKey(iv::ToUtf8(path))).size(); }

// 表示中のフォルダーの page を開き、印を付ける
void MarkPage(Local& app, size_t page)
{
    for (const WPARAM key : {VK_HOME, VK_RIGHT})
        for (size_t i = 0; i < (key == VK_HOME ? 1 : page); ++i) Press(app, key);
    const std::string name = std::to_string(page + 1) + ".jpg";
    CHECK(app.Until([&] { return app.Shows(name); }));
    Press(app, VK_DELETE);
    if (page + 1 < app.window.State().Position().Count()) { // 次の画像へ進むので、戻って確かめる
        CHECK_EQ(app.window.State().Position().Index(), page + 1);
        Press(app, VK_LEFT);
        CHECK(app.Until([&] { return app.Shows(name); }));
    }
    CHECK(ViewLine(app.window) == iv::ToWide(name) + L" (削除の印)");
}

void DeleteMarked(Local& app) { SendMessageW(app.window.Handle(), WM_COMMAND, IDC_DELETE_MARKED, 0); }

bool Exists(const Album& album, int folder, int page) { return std::filesystem::exists(std::filesystem::path(album.Path(folder)) / (std::to_wstring(page) + L".jpg")); }

} // namespace

TEST(MarksAreShownAndSaved)
{
    const TempFolder data;
    const Album album(2);
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    {
        Local app(options);
        ListFolders(app, album, 2);
        app.window.OpenFolder(album.Path(2));
        CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
        CHECK(app.Until([&] { // 前の記録を読み終えるまでは、付けない
            Press(app, VK_DELETE);
            return MarkCount(app.window, album.Path(2)) == 1;
        }));
        CHECK(app.Until([&] { return app.Shows("2.jpg"); })); // 印を付けると、次の画像へ進む
        CHECK(ViewLine(app.window) == L"2.jpg");
        Press(app, VK_LEFT);
        CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
        CHECK(ViewLine(app.window) == L"1.jpg (削除の印)");
        MarkPage(app, 1);
        Press(app, VK_DELETE); // もう一度押すと外れ、同じ画像に留まる
        CHECK(ViewLine(app.window) == L"2.jpg" && app.Shows("2.jpg") && MarkCount(app.window, album.Path(2)) == 1);
        MarkPage(app, 2);
        app.window.ShowList();
        CHECK(TileText(app.window, 1).find(L"2 (削除の印 2)") == 0 && TileText(app.window, 0).find(L"削除の印") == std::wstring::npos);
        CHECK(app.Until([&] { return FileText(data.Path() / L"records.txt").find(",3.jpg") != std::string::npos; }));
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0); // 閉じるときに、最後の位置を保存する
    }
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 2 && app.window.Settled(); }));
    CHECK(TileText(app.window, 1).find(L"2 (削除の印 2)") == 0);
    app.window.OpenFolder(album.Path(2));
    CHECK(app.Until([&] { return app.Shows("3.jpg"); }));
    CHECK(ViewLine(app.window) == L"3.jpg (削除の印)");
    CHECK(Exists(album, 2, 1) && Exists(album, 2, 3)); // 印を付けるだけでは、消えない

    // ほかのアプリで消した画像の印は、読み直したときに外す
    std::filesystem::remove(std::filesystem::path(album.Path(2)) / L"1.jpg");
    app.window.Reload();
    CHECK(app.Until([&] { return MarkCount(app.window, album.Path(2)) == 1; }));
}

TEST(MarkedImagesAreDeletedAfterConfirmation)
{
    const Album album(3); // 3番目は5枚
    iv::MainWindow::Options options;
    std::vector<iv::DeletionSummary> asked;
    bool agree = false;
    options.planDeletion = PlanWithoutRecycling;
    options.confirmDelete = [&](HWND, const iv::DeletionSummary& summary) {
        asked.push_back(summary);
        return agree;
    };
    Local app(options);
    app.window.OpenFolder(album.Path(3));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Settled(); }));
    DeleteMarked(app); // 印がなければ、何も尋ねない
    MarkPage(app, 1);
    MarkPage(app, 4);
    DeleteMarked(app);
    CHECK(app.Until([&] { return asked.size() == 1; }));
    const uint64_t bytes = std::filesystem::file_size(std::filesystem::path(album.Path(3)) / L"2.jpg") + std::filesystem::file_size(std::filesystem::path(album.Path(3)) / L"5.jpg");
    CHECK(asked[0] == (iv::DeletionSummary{0, 2, bytes}));
    CHECK(MarkCount(app.window, album.Path(3)) == 2 && Exists(album, 3, 2) && Exists(album, 3, 5) && NoticeLine(app.window).empty()); // 断れば、何も変えない

    agree = true;
    DeleteMarked(app);
    CHECK(app.Until([&] { return app.Shows("4.jpg"); })); // 末尾を消したので、前のページへ移る
    CHECK(NoticeLine(app.window) == L"2件の画像を削除しました");
    CHECK(ViewLine(app.window) == L"4.jpg" && app.window.State().Position().Count() == 3 && MarkCount(app.window, album.Path(3)) == 0);
    for (int page = 1; page <= 5; ++page) CHECK_EQ(Exists(album, 3, page), page != 2 && page != 5);

    MarkPage(app, 0);
    DeleteMarked(app);
    CHECK(app.Until([&] { return app.Shows("3.jpg"); })); // 昇順で次のページへ移る
    CHECK_EQ(asked.size(), 3u);
}

TEST(MarkedImagesOfTilesAreDeletedTogether)
{
    const Album album(4); // 3、4、5、3枚
    iv::MainWindow::Options options;
    std::vector<iv::DeletionSummary> asked;
    options.planDeletion = PlanWithoutRecycling;
    options.confirmDelete = [&](HWND, const iv::DeletionSummary& summary) {
        asked.push_back(summary);
        std::ofstream(std::filesystem::path(album.Path(2)) / L"3.jpg", std::ios::app) << "x"; // 確認画面を出している間に変わった
        return true;
    };
    Local app(options);
    ListFolders(app, album, 4);
    const auto mark = [&](int folder, std::initializer_list<size_t> pages) {
        app.window.OpenFolder(album.Path(folder));
        CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Page; }));
        for (const size_t page : pages) MarkPage(app, page);
    };
    mark(1, {0, 1, 2});
    mark(2, {0, 1, 2});
    mark(4, {0});
    std::ofstream(std::filesystem::path(album.Path(2)) / L"1.jpg", std::ios::app) << "x";
    app.window.ShowList();
    Choose(app.window.Tiles(), {0, 1, 2});
    DeleteMarked(app);
    CHECK(app.Until([&] { return NoticeLine(app.window).find(L"4件の画像を削除しました") == 0; }));
    CHECK(NoticeLine(app.window) == L"4件の画像を削除しました。印を付けた後に変わった2件は、削除せずに印を外しました");
    CHECK(asked.size() == 1 && asked[0].permanent == 5 && asked[0].changed == 1 && asked[0].unreachable == 0);
    CHECK(app.window.Folders().At(0).error == iv::LoadError::NoImages && app.window.Folders().Count() == 4); // 空になっても、一覧とフォルダーは残る
    CHECK(std::filesystem::is_directory(album.Path(1)) && !Exists(album, 1, 1));
    CHECK(Exists(album, 2, 1) && !Exists(album, 2, 2) && Exists(album, 2, 3) && Exists(album, 2, 4) && app.window.Folders().At(1).pages->size() == 3);
    CHECK(MarkCount(app.window, album.Path(1)) == 0 && MarkCount(app.window, album.Path(2)) == 0);
    CHECK(MarkCount(app.window, album.Path(4)) == 1 && Exists(album, 4, 1)); // 選んでいないフォルダーは、そのまま
}

TEST(MarksAreClearedByFolder)
{
    const TempFolder data;
    const Album album(3); // 3、4、5枚
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.saveDelay = std::chrono::milliseconds(50);
    std::vector<size_t> asked;
    bool agree = false;
    options.confirmClearMarks = [&](HWND, size_t count) {
        asked.push_back(count);
        return agree;
    };
    const auto counts = [&](const Local& app) { return std::vector{MarkCount(app.window, album.Path(1)), MarkCount(app.window, album.Path(2)), MarkCount(app.window, album.Path(3))}; };
    using Counts = std::vector<size_t>;
    {
        Local app(options);
        const auto clear = [&] { SendMessageW(app.window.Handle(), WM_COMMAND, IDC_CLEAR_MARKS, 0); };
        ListFolders(app, album, 3);
        CHECK(app.Until([&] { return app.window.Settled(); }));
        const auto open = [&](int folder) {
            app.window.OpenFolder(album.Path(folder));
            CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Page && app.window.Settled(); }));
        };
        open(1);
        clear(); // 印がなければ、何も尋ねない
        CHECK(asked.empty());
        for (const size_t page : {0, 1}) MarkPage(app, page);
        open(2);
        MarkPage(app, 0);
        open(3);
        for (const size_t page : {0, 2, 3}) MarkPage(app, page);

        // 閲覧中は、表示中のフォルダーだけ
        clear();
        CHECK(asked == Counts{3} && counts(app) == (Counts{2, 1, 3}) && ViewLine(app.window) == L"4.jpg (削除の印)"); // 断れば、何も変えない
        agree = true;
        clear();
        CHECK(asked == (Counts{3, 3}) && counts(app) == (Counts{2, 1, 0}));
        CHECK(ViewLine(app.window) == L"4.jpg" && app.Shows("4.jpg")); // 同じ画像に留まる

        // 1件だけなら、尋ねない
        agree = false;
        app.window.ShowList();
        Choose(app.window.Tiles(), {1, 2});
        clear();
        CHECK(asked.size() == 2 && counts(app) == (Counts{2, 0, 0}) && TileText(app.window, 1).find(L"削除の印") == std::wstring::npos);
        CHECK(TileText(app.window, 0).find(L"削除の印 2") != std::wstring::npos);

        // 選んだフォルダーをまとめて
        open(2);
        for (const size_t page : {0, 1}) MarkPage(app, page);
        app.window.ShowList();
        agree = true;
        Choose(app.window.Tiles(), {0, 1});
        clear();
        CHECK(asked.back() == 4 && counts(app) == (Counts{0, 0, 0}));
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    }
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 3 && app.window.Settled(); }));
    CHECK(counts(app) == (Counts{0, 0, 0})); // 再起動しても、外れたまま
    for (int folder = 1; folder <= 3; ++folder) CHECK(Exists(album, folder, 1) && Exists(album, folder, 3)); // 画像は消さない
}

TEST(NothingIsDeletedWhileUnreachable)
{
    const Album album(1);
    iv::MainWindow::Options options;
    options.planDeletion = [](const std::wstring&, const std::vector<iv::FileMark>&, const std::stop_token&) {
        iv::DeletionPlan plan;
        plan.error = iv::LoadError::Unreachable;
        return plan;
    };
    options.confirmDelete = [](HWND, const iv::DeletionSummary&) { return CHECK(false); };
    options.deleteFiles = [](const std::wstring&, const std::vector<iv::FileMark>&, iv::DeleteMethod, const std::function<void()>&, const std::stop_token&) {
        CHECK(false);
        return iv::DeletionResult{};
    };
    Local app(options);
    app.window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg"); }));
    MarkPage(app, 0);
    DeleteMarked(app);
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"1件のフォルダーは確認できず、削除していません(保存場所に接続不可)"; }));
    CHECK(MarkCount(app.window, album.Path(1)) == 1 && Exists(album, 1, 1) && app.Shows("1.jpg"));
}

TEST(DeletionShowsProgressAndStops)
{
    const Album album(3);
    iv::MainWindow::Options options;
    std::atomic<bool> planning = true;
    options.planDeletion = [&](const std::wstring& folder, const std::vector<iv::FileMark>& marks, const std::stop_token& stop) {
        while (planning && !stop.stop_requested()) std::this_thread::yield();
        return PlanWithoutRecycling(folder, marks, stop);
    };
    options.confirmDelete = [](HWND, const iv::DeletionSummary&) { return true; };
    options.deleteFiles = [](const std::wstring& folder, const std::vector<iv::FileMark>& targets, iv::DeleteMethod method, const std::function<void()>& advanced, const std::stop_token& stop) {
        iv::DeletionResult result = iv::DeleteFiles(folder, {targets[0]}, method, advanced, stop);
        while (!stop.stop_requested()) std::this_thread::yield(); // 2件目で、保存場所が応答しない
        result.stopped = true;
        return result;
    };
    Local app(options);
    app.window.OpenFolder(album.Path(3));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && app.window.Settled(); }));
    for (const size_t page : {0, 1, 2}) MarkPage(app, page);
    DeleteMarked(app);
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"削除する画像を確認中" && NoticeButton(app.window, IDC_CANCEL_LOADING); }));
    SendMessageW(NoticeButton(app.window, IDC_CANCEL_LOADING), BM_CLICK, 0, 0); // 確認の途中なら、すぐにやめる
    CHECK(NoticeLine(app.window).empty() && MarkCount(app.window, album.Path(3)) == 3);
    planning = false;
    DeleteMarked(app);
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"画像を削除中(1/3)" && NoticeButton(app.window, IDC_CANCEL_LOADING); }));
    Press(app, VK_DELETE); // 消している間は、印を変えない
    CHECK_EQ(MarkCount(app.window, album.Path(3)), 3u);
    Press(app, VK_LEFT); // 閲覧は続けられる
    CHECK(app.Until([&] { return app.Shows("2.jpg"); }));
    const auto begin = std::chrono::steady_clock::now();
    SendMessageW(NoticeButton(app.window, IDC_CANCEL_LOADING), BM_CLICK, 0, 0);
    CHECK(app.Until([&] { return NoticeLine(app.window) == L"1件の画像を削除しました。途中で中止しました"; }));
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
    CHECK(MarkCount(app.window, album.Path(3)) == 2 && !Exists(album, 3, 1) && Exists(album, 3, 2) && app.Shows("2.jpg") && app.window.State().Position().Count() == 4);
}

TEST(UnseenPageIsNotMarked)
{
    const Nas nas(1);
    nas.state->pageError = iv::LoadError::BadImage;
    Local app(nas.Options());
    app.window.OpenFolders(nas.Paths(1));
    CHECK(app.Until([&] { return HasError(app.window, iv::LoadError::BadImage); }));
    Press(app, VK_DELETE); // 壊れた画像にも付けられる
    CHECK_EQ(app.window.Records().All().size(), 1u);
    const auto marks = [&] { return app.window.Records().All()[0].marks.size(); };
    CHECK_EQ(marks(), 1u);
    PostMessageW(app.window.View().Handle(), WM_KEYDOWN, VK_RIGHT, 1); // 続けて押す。次の画像は、まだ表示していない
    PostMessageW(app.window.View().Handle(), WM_KEYDOWN, VK_DELETE, 1);
    MSG message;
    bool loading = false;
    for (int i = 0; i < 2 && GetMessageW(&message, app.window.View().Handle(), WM_KEYDOWN, WM_KEYDOWN) > 0; ++i) {
        loading = app.window.State().CurrentScreen() == iv::Screen::Loading;
        app.window.PreTranslate(message);
    }
    CHECK(!loading || marks() == 1);
}

TEST(PdfPagesTurnLikeImages)
{
    const TempFolder folder, data;
    folder.Write(L"1.jpg", MakeJpeg(300, 200));
    folder.Write(L"2.pdf", MakePdf({3}));
    folder.Write(L"3.pdf", MakePdf({2, true}));
    folder.Write(L"4.pdf", std::vector<uint8_t>(100));
    {
        const App app(IV_APP_PATH, data);
        app.Drop(folder.Path().wstring());
        CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
        CHECK(app.PageText() == L"1/6");
        for (const wchar_t* text : {L"2.pdf(1 / 3 ページ)", L"2.pdf(2 / 3 ページ)", L"2.pdf(3 / 3 ページ)", L"パスワード付きの PDF は表示できません\n3.pdf", L"PDF を開けません\n4.pdf"}) {
            app.Key(VK_RIGHT);
            CHECK(WaitUntil([&] { return app.ViewText() == text; }));
        }
        for (int i = 0; i < 3; ++i) app.Key(VK_LEFT);
        CHECK(WaitUntil([&] { return app.ViewText() == L"2.pdf(2 / 3 ページ)"; }));
        CHECK_EQ(app.Close(), 0);
    }
    const App app(IV_APP_PATH, data); // 最後に見たページから始まる
    CHECK(WaitUntil([&] { return app.ListShown() && SendMessageW(app.Tiles(), LVM_GETITEMCOUNT, 0, 0) == 1; }));
    app.Key(VK_RETURN);
    CHECK(WaitUntil([&] { return app.ViewText() == L"2.pdf(2 / 3 ページ)"; }));
    CHECK_EQ(app.Close(), 0);
}

TEST(PdfPageFillsScreenAndZoomsSharply)
{
    const TempFolder folder;
    folder.Write(L"1.pdf", MakePdf({2}));
    folder.Write(L"2.jpg", MakeJpeg(300, 200));
    Local app;
    iv::ImageView& view = app.window.View();
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return app.Shows("1.pdf"); }));
    const iv::Size area = view.Area();
    CHECK(app.window.FindImage(0)->size == iv::Fit({16384, 10923}, area)); // 元の大きさによらず、画面いっぱい
    view.ZoomBy(10);
    CHECK(app.Until([&] { return view.ZoomState().Percent() == 400 && !view.WantedDetail(); }));
    CHECK(view.DetailBytes() > iv::DecodedBytes(area));
    view.ZoomBy(-10);

    // 印は、まだ付けられない。1ページのつもりで、全体を消さないため
    app.Key(VK_DELETE);
    app.Key(VK_END);
    CHECK(app.Until([&] { return app.Shows("2.jpg"); }));
    app.Key(VK_DELETE);
    CHECK(app.Until([&] { return view.Mark() == L"削除の印"; }));
    app.Key(VK_HOME);
    CHECK(app.Until([&] { return app.Shows("1.pdf"); }));
    CHECK(view.Mark().empty());
}

TEST(PdfIsShownFromCopyWhileDisconnected)
{
    const TempFolder folder, data;
    folder.Write(L"1.pdf", MakePdf({5, false, 300000}));
    const auto connected = std::make_shared<std::atomic<bool>>(true);
    iv::MainWindow::Options options;
    options.stateFolder = data.Path().wstring();
    options.copies.folder = (data.Path() / L"copies").wstring();
    options.copies.freeSpace = [](const std::wstring&) { return std::optional<uint64_t>(100ull << 30); };
    options.copies.roomTimeout = std::chrono::seconds(20);
    options.readFolder = [connected](const std::wstring& path, const std::stop_token& stop) {
        if (!*connected) throw iv::LoadFailure(iv::LoadError::Unreachable, "test");
        auto pages = iv::ReadFolder(path, stop);
        for (iv::PageInfo& page : pages) page.direct = false, page.notDownloaded = true; // 内蔵ドライブでも、複製の対象にする
        return pages;
    };
    {
        Local app(options);
        app.window.OpenFolder(folder.Path().wstring());
        CHECK(app.Until([&] { return app.Shows("1.pdf") && app.window.Settled(); }));
        app.Key(VK_RIGHT);
        CHECK(app.Until([&] { return app.window.Copies()->Idle() && app.window.Copies()->Count() == 1; }));
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0); // 見ていた位置を保存する
    }
    *connected = false;
    std::filesystem::remove(folder.Path() / L"1.pdf");
    Local app(options);
    CHECK(app.Until([&] { return app.window.Folders().Count() == 1 && app.window.Folders().At(0).fromCopy; }));
    app.Key(VK_RETURN);
    const auto shows = [&](size_t page) { return app.window.State().Position().Index() == page && app.Shows("1.pdf"); };
    CHECK(app.Until([&] { return shows(1); })); // 前に見ていたページ
    app.Key(VK_END);
    CHECK(app.Until([&] { return shows(4); }));
    app.window.View().ZoomBy(10);
    CHECK(app.Until([&] { return app.window.View().ZoomState().Percent() == 400 && !app.window.View().WantedDetail(); }));
    CHECK(app.Until([&] { return NoticeLine(app.window).ends_with(L"(複製を表示中)"); }));
}

TEST(LargePdfShowsReadProgress)
{
    const TempFolder folder;
    const std::vector<uint8_t> file = MakePdf({3});
    folder.Write(L"1.pdf", file);
    const auto done = std::make_shared<std::atomic<uint64_t>>(0);
    const auto stopped = std::make_shared<std::atomic<bool>>(false);
    iv::MainWindow::Options options;
    options.slowDelay = std::chrono::milliseconds(400);
    options.readFolder = [](const std::wstring& path, const std::stop_token& stop) {
        auto pages = iv::ReadFolder(path, stop);
        for (iv::PageInfo& page : pages) page.direct = false; // NAS にあるものとする
        return pages;
    };
    options.pageFunctions.readPdf = [=](const std::wstring&, const std::stop_token& stop, std::atomic<uint64_t>& progress) {
        while (*done < file.size() && !stop.stop_requested()) {
            progress = done->load();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (stop.stop_requested()) {
            *stopped = true;
            throw iv::LoadFailure(iv::LoadError::ReadFailed, "test");
        }
        return iv::FileBytes(file.begin(), file.end());
    };
    Local app(options);
    const auto text = [&] {
        wchar_t buffer[200]{};
        GetWindowTextW(app.window.View().Handle(), buffer, 200);
        return std::wstring(buffer);
    };
    app.window.OpenFolder(folder.Path().wstring());
    CHECK(app.Until([&] { return text() == L"読み込み中 0%"; }));
    CHECK(app.Until([&] { return text().starts_with(L"保存場所から応答がありません"); })); // 進まない
    *done = file.size() / 2;
    CHECK(app.Until([&] { return text() == L"読み込み中 49%" || text() == L"読み込み中 50%"; })); // 応答が戻った

    SendMessageW(app.window.Handle(), WM_COMMAND, IDC_CANCEL_LOADING, 0);
    CHECK(app.Until([&] { return app.window.State().CurrentScreen() == iv::Screen::Error && *stopped; }));
    *done = file.size();
    app.Key(VK_F5);
    CHECK(app.Until([&] { return app.Shows("1.pdf"); }));
}

// 不具合: 画像を表示した後に PDF を開くと、終了するときに、Windows の PDF の部品が異常終了した
TEST(PdfAfterImagesClosesCleanly)
{
    const TempFolder images, pdfs, data;
    images.Write(L"1.jpg", MakeJpeg(300, 200));
    pdfs.Write(L"1.pdf", MakePdf({3}));
    const App app(IV_APP_PATH, data);
    app.Drop(images.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg"; }));
    app.Drop(pdfs.Path().wstring());
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.pdf(1 / 3 ページ)"; }));
    app.Key(VK_RIGHT);
    CHECK(WaitUntil([&] { return app.ViewText() == L"1.pdf(2 / 3 ページ)"; }));
    CHECK_EQ(app.Close(), 0);
}

namespace {

// 配布元の代わり。found を配布元にある版とする
struct UpdateServer {
    struct State {
        std::atomic<int> checks = 0, opened = 0;
        std::atomic<bool> blocked = false, opens = true;
        std::mutex mutex;
        std::optional<iv::AppVersion> found = iv::ParseVersion("1.1.0.0");
    };
    std::shared_ptr<State> state = std::make_shared<State>();

    iv::MainWindow::Options Options() const
    {
        iv::MainWindow::Options options;
        options.version = "1.0.0";
        options.findVersion = [state = state] {
            WaitUntil([&] { return !state->blocked; }, std::chrono::seconds(30));
            const std::scoped_lock lock(state->mutex);
            ++state->checks;
            return state->found;
        };
        options.openUpdate = [state = state] { return ++state->opened, state->opens.load(); };
        return options;
    }
    void Set(const char* version) const
    {
        const std::scoped_lock lock(state->mutex);
        state->found = iv::ParseVersion(version);
    }
};

const wchar_t kUpdateLine[] = L"新しい版 1.1.0 があります";

} // namespace

TEST(NewVersionIsAnnouncedUntilPostponed)
{
    const Album album(1);
    const UpdateServer server;
    Local app(server.Options());
    iv::MainWindow& window = app.window;
    CHECK(app.Until([&] { return NoticeLine(window) == kUpdateLine; }));
    CHECK(NoticeButton(window, IDC_UPDATE_START) && NoticeButton(window, IDC_UPDATE_LATER) && !window.Notices().HasFocus());
    window.OpenFolder(album.Path(1));
    CHECK(app.Until([&] { return app.Shows("1.jpg") && window.Settled(); }));
    CHECK(NoticeLine(window) == kUpdateLine);
    app.Key(VK_F11); // 全画面では、見るのを妨げない
    CHECK(app.Until([&] { return !window.Notices().Visible(); }));
    app.Key(VK_F11);
    CHECK(app.Until([&] { return NoticeLine(window) == kUpdateLine; }));
    const auto press = [&](int command, WPARAM key) { // 別のアプリが前に出てフォーカスが失われても、ボタンに届ける
        const HWND button = NoticeButton(window, command);
        if (GetFocus() != button) SetFocus(button);
        PostMessageW(button, WM_KEYDOWN, key, 1);
    };
    app.Key(VK_TAB); // キーボードだけでも選べる
    CHECK(app.Until([&] { return GetFocus() == NoticeButton(window, IDC_UPDATE_START); }));
    press(IDC_UPDATE_START, VK_TAB);
    CHECK(app.Until([&] { return GetFocus() == NoticeButton(window, IDC_UPDATE_LATER); }));
    press(IDC_UPDATE_LATER, VK_RETURN);
    CHECK(app.Until([&] { return !window.Notices().Visible() && GetFocus() == window.View().Handle(); }));
    CHECK(server.state->opened == 0 && server.state->checks == 1);
    UseDialog(window, [&](HWND dialog) { // 「後で」を押した後も、設定画面からは更新できる
        CHECK(ItemText(dialog, IDC_UPDATE_STATUS) == L"バージョン 1.0.0(新しい版 1.1.0 があります)" && ItemText(dialog, IDC_UPDATE) == L"更新(&U)");
        PostMessageW(GetDlgItem(dialog, IDC_UPDATE), BM_CLICK, 0, 0);
        CHECK(WaitUntil([&] { return server.state->opened == 1; }));
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
}

TEST(UpdateButtonOpensInstaller)
{
    const UpdateServer server;
    server.state->opens = false;
    Local app(server.Options());
    iv::MainWindow& window = app.window;
    CHECK(app.Until([&] { return NoticeLine(window) == kUpdateLine; }));
    SendMessageW(NoticeButton(window, IDC_UPDATE_START), BM_CLICK, 0, 0);
    CHECK(app.Until([&] { return NoticeLine(window) == L"更新の画面を開けません。もう一度お試しください"; }));
    server.state->opens = true;
    SendMessageW(NoticeButton(window, IDC_UPDATE_START), BM_CLICK, 0, 0);
    CHECK(app.Until([&] { return !window.Notices().Visible(); }));
    CHECK(server.state->opened == 2 && IsWindow(window.Handle())); // 自分では終わらない
}

TEST(NothingIsAnnouncedWithoutNewVersion)
{
    const UpdateServer server;
    for (const char* version : {"1.0.0", "0.9.9", ""}) {
        server.Set(version);
        const int before = server.state->checks;
        Local app(server.Options());
        CHECK(app.Until([&] { return server.state->checks == before + 1; }));
        UseDialog(app.window, [&](HWND dialog) {
            const wchar_t* expected = *version ? L"バージョン 1.0.0(最新)" : L"バージョン 1.0.0(更新を確認できません)";
            CHECK(WaitUntil([&] { return ItemText(dialog, IDC_UPDATE_STATUS) == expected; }));
            PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        });
        CHECK(!app.window.Notices().Visible());
    }
}

TEST(SettingsCheckForUpdate)
{
    const UpdateServer server;
    server.Set("");
    Local app(server.Options());
    CHECK(app.Until([&] { return server.state->checks == 1; }));
    UseDialog(app.window, [&](HWND dialog) {
        const auto status = [&] { return ItemText(dialog, IDC_UPDATE_STATUS); };
        CHECK(WaitUntil([&] { return status() == L"バージョン 1.0.0(更新を確認できません)"; }));
        CHECK(ItemText(dialog, IDC_UPDATE) == L"更新を確認(&U)" && Enabled(dialog, IDC_UPDATE));
        server.state->blocked = true; // 配布元が応答しない
        PostMessageW(GetDlgItem(dialog, IDC_UPDATE), BM_CLICK, 0, 0);
        CHECK(WaitUntil([&] { return status() == L"バージョン 1.0.0(更新を確認中)"; }));
        Click(dialog, IDC_UPDATE); // 続けて押しても、2つ目は始めない
        CHECK(Enabled(dialog, IDOK));
        server.Set("1.0.0");
        server.state->blocked = false;
        CHECK(WaitUntil([&] { return status() == L"バージョン 1.0.0(最新)"; }));
        CHECK_EQ(server.state->checks.load(), 2);
        server.Set("1.1.0");
        PostMessageW(GetDlgItem(dialog, IDC_UPDATE), BM_CLICK, 0, 0);
        CHECK(WaitUntil([&] { return ItemText(dialog, IDC_UPDATE) == L"更新(&U)"; }));
        server.state->opens = false;
        PostMessageW(GetDlgItem(dialog, IDC_UPDATE), BM_CLICK, 0, 0);
        CHECK(WaitUntil([&] { return ItemText(dialog, IDC_MESSAGE) == L"更新の画面を開けません。もう一度お試しください"; }));
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
    CHECK(app.window.Notices().Visible()); // 閉じても、帯で知らせている
    Local other; // インストールしていない版
    UseDialog(other.window, [&](HWND dialog) {
        CHECK(ItemText(dialog, IDC_UPDATE_STATUS).ends_with(L"(未インストール)") && !Enabled(dialog, IDC_UPDATE));
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
    });
}

TEST(UnresponsiveUpdateSourceDoesNotDelayExit)
{
    const UpdateServer server;
    server.state->blocked = true;
    std::chrono::steady_clock::time_point begin;
    {
        Local app(server.Options());
        CHECK(!app.window.Notices().Visible());
        begin = std::chrono::steady_clock::now();
        SendMessageW(app.window.Handle(), WM_CLOSE, 0, 0);
    }
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(2));
    server.state->blocked = false;
}

// 更新のときは、開いている画面があっても、記録を保存して終わる
TEST(ClosingForUpdateSavesAndExits)
{
    const Album album(2);
    for (const int command : {0, IDC_SETTINGS, IDC_HISTORY, IDC_OPEN, IDC_RESET_ALL}) {
        const TempFolder data;
        const App app(IV_APP_PATH, data);
        app.Drop({album.Path(1), album.Path(2)});
        CHECK(WaitUntil([&] { return app.ViewText() == L"1.jpg" && FileText(data.Path() / L"folders.txt").find("\\2") != std::string::npos; }));
        app.Key(VK_RIGHT);
        CHECK(WaitUntil([&] { return app.ViewText() == L"2.jpg"; }));
        HWND dialog = nullptr;
        if (command == IDC_RESET_ALL) {
            app.Key(VK_ESCAPE);
            CHECK(WaitUntil([&] { return app.ListShown(); }));
        }

        if (command) {
            CHECK(WaitUntil([&] {
                PostMessageW(app.Main(), WM_COMMAND, command, 0);
                return WaitUntil([&] { return (dialog = FindDialog(app.ProcessId())) != nullptr; }, std::chrono::milliseconds(1000));
            }));
        }
        CHECK(SendMessageW(app.Main(), WM_QUERYENDSESSION, 0, ENDSESSION_CLOSEAPP) != 0);
        SendMessageW(app.Main(), WM_ENDSESSION, TRUE, ENDSESSION_CLOSEAPP);
        PostMessageW(app.Main(), WM_CLOSE, 0, 0);
        DWORD code = 99;
        if (!CHECK(WaitForSingleObject(app.Process(), 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(app.Process(), &code) && code == 0)) std::cerr << "  command " << command << " code " << code << "\n";
        CHECK(FileText(data.Path() / L"folders.txt").find("2.jpg") != std::string::npos); // 最後に見た位置
    }
}
