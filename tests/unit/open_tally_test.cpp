#include "core/open_tally.h"
#include "test.h"

using namespace iv;
using Result = OpenTally::Result;

namespace {

bool Shows(const OpenTally& tally, size_t done, size_t total) { return tally.Shown() == OpenTally::Progress{done, total}; }

} // namespace

TEST(OpenTallyCountsGivenFolders)
{
    OpenTally tally(3);
    CHECK(tally.Several() && Shows(tally, 0, 3));
    tally.Finish(Result::Added);
    CHECK(Shows(tally, 1, 3));
    tally.Finish(Result::Listed); // すでに一覧にあったものは、進んだと数えるが、読み込んだとは数えない
    tally.Finish(Result::Failed);
    CHECK(Shows(tally, 3, 3) && tally.Added() == 1 && tally.Failed() == 1);
}

TEST(OpenTallyIgnoresSingleFolder)
{
    OpenTally tally(1);
    CHECK(!tally.Several() && Shows(tally, 0, 1));
    tally.Finish(Result::Added);
    CHECK(!tally.Several() && tally.Added() == 1);
    CHECK(!OpenTally().Several());

    OpenTally parent(1); // 画像のあるサブフォルダーが1つだけの親
    parent.Subfolder(Result::Added, 0, 0);
    parent.FinishParent(0);
    CHECK(!parent.Several() && Shows(parent, 1, 1));
}

TEST(OpenTallyCountsSubfolders)
{
    OpenTally tally(2); // 親フォルダーと、ふつうのフォルダー
    tally.Subfolder(Result::Added, 4, 0);
    CHECK(Shows(tally, 1, 6)); // 残りの4件と、次のフォルダー
    tally.Subfolder(Result::Listed, 1, 2); // 間の2件は読めなかった
    CHECK(Shows(tally, 4, 6) && tally.Failed() == 2);
    tally.FinishParent(2); // 最後の1件には画像がなかった
    CHECK(Shows(tally, 4, 5));
    tally.Finish(Result::Added);
    CHECK(Shows(tally, 5, 5) && tally.Added() == 2 && tally.Failed() == 2);

    OpenTally broken(1); // サブフォルダーを探す途中で失敗した
    broken.Subfolder(Result::Added, 3, 0);
    broken.Finish(Result::Failed);
    CHECK(broken.Several() && Shows(broken, 2, 2) && broken.Failed() == 1);
}