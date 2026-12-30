#include "app_driver.h"
#include "sample_image.h"
#include "temp_folder.h"
#include "test.h"
#include "ui/main_window.h"
#include "ui/resource.h"

#include <dbt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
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
int FocusRing(iv::MainWindow& window, HWND button)
{
    const HWND notice = window.Notices().Handle();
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
    CHECK(app.Until([&] { return app.Shows("1.jpg") && NoticeLine(app.window) == L"複製先を使えません"; }));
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
