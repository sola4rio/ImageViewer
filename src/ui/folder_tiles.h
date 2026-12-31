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
#include <vector>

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
        int rating = 0; // 評価。左上の隅に、その数の星を出す
        size_t marks = 0; // 削除の印の数。左下の隅に出す
    };
    struct Handler {
        std::function<Tile(size_t index)> tile;
        std::function<void(size_t index)> open;
        std::function<void(const std::vector<size_t>& indices)> remove; // 選んでいるものを外す。1件以上で、昇順
        std::function<void(size_t index)> action; // タイルの中のボタンが押された
        // before の前に、並びの順を保って集める。移した後の先頭の位置を返す。移せなければ nullopt
        std::function<std::optional<size_t>(const std::vector<size_t>& indices, size_t before)> move;
        // 見えている範囲か選択が変わった
        std::function<void()> viewChanged;
        std::function<std::wstring(size_t index)> tip; // ツールチップの文
        std::function<bool()> canMove; // 並べ替えられるか。始めるときに尋ねる
        std::function<uint64_t(size_t index)> id; // 並びが変わっても、同じフォルダーなら同じ値
    };

    FolderTiles(HWND parent, Handler handler);

    // 件数と中身が変わった。selected を選び、見える位置までスクロールする。
    // keep なら、並びが変わっても同じものを選んだままにする。残っているものがなければ selected を選ぶ
    void Reset(size_t count, size_t selected, bool keep = false);
    void Redraw(size_t index);
    // DPI、配色、フォントが変わったときに作り直す。
    void Rebuild();

    // 操作の中心になる1件。複数を選んでいたら、そのうちのフォーカスのあるもの
    size_t Selected() const;
    // 選んでいるものすべて。昇順
    std::vector<size_t> SelectedAll() const;
    // 画面上の位置 at にあるタイル。選んでいなければ、それだけを選ぶ。余白なら nullopt
    std::optional<size_t> SelectAt(POINT at);
    // キーボードで開くメニューの、画面上の位置。操作の中心のタイルが見えるようにする
    POINT MenuPosition();
    // indices だけを選び、focus を操作の中心にする
    void Select(const std::vector<size_t>& indices, size_t focus);
    // 選んでいるタイルを、左右か上下へ1つ分動かす。離れているものは1か所に集める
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
    static LRESULT CALLBACK ListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR tiles);
    LRESULT OnDraw(const NMLVCUSTOMDRAW& draw);
    void DrawTile(HDC dc, size_t index);
    void DrawInsertionMark(HDC dc) const;
    void Layout();
    void SetSpacing(int iconHeight);
    void FillCells();
    void Select(size_t index) { Select(std::vector{index}, index); }
    void SelectEverything();
    std::vector<uint64_t> Ids() const;
    // 先頭のタイルのマスの左上
    POINT Origin() const;
    void BeginDrag(size_t index);
    void DragTo(POINT at);
    void EndDrag(bool commit);
    void AutoScroll();
    void MoveTiles(const std::vector<size_t>& indices, size_t before);

    Handler handler_;
    HWND list_ = nullptr; // 子なので、一緒に破棄される
    TileLayout layout_;
    UniqueFont font_;
    UniqueImageList spacing_; // タイルの大きさをリストに伝えるためだけに使う
    int iconHeight_ = 0;
    size_t count_ = 0;
    ListPosition reported_;
    bool reportPending_ = false;
    bool selecting_ = false; // Select の途中
    bool naming_ = false; // 読み上げなどに、名前を尋ねられている
    std::vector<uint64_t> ids_; // 今リストに出しているもの。メモリが足りずに控えられなければ空
    std::vector<size_t> dragging_; // 並べ替えているタイル。昇順
    std::optional<size_t> insertion_;
    std::function<void()> observer_;
};

} // namespace iv
