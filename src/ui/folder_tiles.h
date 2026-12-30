#pragma once

#include "core/preload_plan.h"
#include "core/tile_layout.h"
#include "platform/handles.h"
#include "platform/image_decoder.h"
#include "ui/bottom_bar.h"
#include "ui/window.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace iv {

// 一覧モード。標準の仮想リストに、タイルを自前で描く。
class FolderTiles : public Window<FolderTiles> {
public:
    struct Tile {
        std::wstring name;
        std::wstring badge = L"!"; // 画像と message の両方があるときに、画像の隅に出す印
        std::wstring message; // 画像の代わりに出す文。画像があれば、印だけを付ける。読み上げにも使う
        std::shared_ptr<const Image> picture; // なければ null
        std::wstring action; // タイルの中に出すボタンの文字。空なら出さない
    };
    struct Handler {
        std::function<Tile(size_t index)> tile;
        std::function<void(size_t index)> open;
        std::function<void(size_t index)> remove;
        std::function<void(size_t index)> action; // タイルの中のボタンが押された
        // before の前に移す。移した後の位置を返す
        std::function<size_t(size_t from, size_t before)> move;
        // 見えている範囲か選択が変わった
        std::function<void()> viewChanged;
        std::function<std::wstring(size_t index)> tip; // ツールチップの文
        std::function<bool()> canMove; // 並べ替えられるか。始めるときに尋ねる
    };

    FolderTiles(HWND parent, Handler handler);

    // 件数と中身が変わった。selected を選び、見える位置までスクロールする
    void Reset(size_t count, size_t selected);
    void Redraw(size_t index);
    // DPI、配色、フォントが変わったときに作り直す。
    void Rebuild();

    size_t Selected() const;
    // 選んでいるタイルを、左右か上下へ1つ分動かす
    void MoveSelected(WPARAM arrowKey);
    ListPosition Visible() const;
    // 余白を含む、タイル1つ分の範囲
    RECT CellRect(size_t index) const;
    // タイルの中のボタンの範囲。狭くて置けなければ空
    RECT ButtonRect(size_t index) const;
    Size PictureSize() const { return layout_.picture; }

    HWND List() const { return list_; }
    void TakeFocus() const { SetFocus(list_); }
    // 並べ替えの途中なら取り消して true
    bool CancelDrag();

    void SetPaintObserver(std::function<void()> observer) { observer_ = std::move(observer); }

private:
    friend class Window<FolderTiles>;

    std::optional<LRESULT> OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    std::optional<LRESULT> OnNotify(const NMHDR& header, LPARAM lParam);
    LRESULT OnDraw(const NMLVCUSTOMDRAW& draw);
    void DrawTile(HDC dc, size_t index);
    void DrawInsertionMark(HDC dc) const;
    void Layout();
    void SetSpacing(int iconHeight);
    void FillCells();
    void Select(size_t index);
    // 先頭のタイルのマスの左上
    POINT Origin() const;
    void BeginDrag(size_t index);
    void DragTo(POINT at);
    void EndDrag(bool commit);
    void AutoScroll();
    void MoveTile(size_t from, size_t before);

    Handler handler_;
    HWND list_ = nullptr; // 子なので、一緒に破棄される
    TileLayout layout_;
    UniqueFont font_;
    UniqueImageList spacing_; // タイルの大きさをリストに伝えるためだけに使う
    int iconHeight_ = 0;
    size_t count_ = 0;
    ListPosition reported_;
    bool reportPending_ = false;
    std::optional<size_t> dragging_, insertion_;
    std::function<void()> observer_;
};

} // namespace iv
