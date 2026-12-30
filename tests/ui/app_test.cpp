#include "app_driver.h"
#include "sample_image.h"
#include "temp_folder.h"
#include "test.h"
#include "ui/main_window.h"
#include "ui/resource.h"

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