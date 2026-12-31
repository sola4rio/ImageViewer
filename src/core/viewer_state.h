#pragma once

#include "core/load_error.h"
#include "core/navigator.h"
#include "core/page_list.h"

#include <cstdint>
#include <string>

namespace iv {

enum class Screen { Welcome, Loading, Page, Error };

// 何を表示するかの判断。読み込みの要求には番号を付け、古い番号の結果は受け付けない。
class ViewerState {
public:
    // 別のフォルダーを開き始める。戻り値は要求の番号
    uint64_t BeginOpen(std::string folder);
    // start のページから始める。受け付けたら true。古い要求の結果なら false
    bool FinishOpen(uint64_t request, LoadError error, PageList pages, size_t start = 0);
    // 開いているフォルダーのページを差し替え、index を表示する。samePage なら今の画像を残す。失敗の表示は、読み直しに変える
    void Refresh(PageList pages, size_t index, bool samePage);
    // 何も開いていない状態に戻す
    void Close();

    bool MoveBy(int64_t delta);
    bool MoveToFirst();
    bool MoveToLast();

    // 表示中のページの読み込みを始める。表示済みの画像は、差し替えるまで残す。戻り値は要求の番号
    uint64_t BeginPage();
    bool FinishPage(uint64_t request, LoadError error);

    Screen CurrentScreen() const { return screen_; }
    LoadError Error() const { return error_; }
    const Navigator& Position() const { return navigator_; }
    const std::string& Folder() const { return folder_; }
    const PageList& Pages() const { return pages_; }
    // 直前のめくり方向。1 か -1
    int Direction() const { return direction_; }
    // ページがないときは空
    std::string PageName() const;
    // 最後に見た位置として保存する文字列。ページがないときは空
    std::string PageId() const;

private:
    bool AfterMove(size_t before);

    std::string folder_;
    PageList pages_; // なければ null
    Navigator navigator_;
    int direction_ = 1;
    Screen screen_ = Screen::Welcome;
    LoadError error_ = LoadError::None;
    uint64_t lastRequest_ = 0;
    uint64_t openRequest_ = 0; // 0 なら待っていない
    uint64_t pageRequest_ = 0;
};

} // namespace iv
