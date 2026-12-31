#pragma once

#include <cstddef>

namespace iv {

// 一度に開いたフォルダーの、進み具合と結果の件数(docs/behavior.md 5.8)。
// 親フォルダーは、画像のあるサブフォルダーが見つかったら、その分に置き換えて数える。
class OpenTally {
public:
    enum class Result {
        Added,
        Listed, // すでに一覧にあった。進んだと数えるが、読み込んだとは数えない
        Failed,
    };
    struct Progress {
        size_t done = 0, total = 0;
        bool operator==(const Progress&) const = default;
    };

    explicit OpenTally(size_t given = 0);
    // 読んでいる親フォルダーの中に見つかった。remaining はまだ調べていない数、unread はこの親で読めなかった数の合計
    void Subfolder(Result result, size_t remaining, size_t unread);
    void FinishParent(size_t unread);
    // 渡されたものの1件を読み終えた。親フォルダーを途中で読めなくなったときも、これを呼ぶ
    void Finish(Result result);

    Progress Shown() const;
    size_t Added() const { return added_; }
    size_t Failed() const { return failed_ + unread_; }
    // 一度でも2件以上になったか。そのときだけ、進捗と完了を知らせる
    bool Several() const { return several_; }

private:
    void Count(Result result);
    void CloseParent();
    void Watch() { several_ |= Shown().total > 1; }

    size_t waiting_ = 0; // 渡されたもののうち、読み終えていない数
    size_t added_ = 0, listed_ = 0, failed_ = 0;
    bool inside_ = false; // 親フォルダーの中を調べている
    size_t remaining_ = 0, unread_ = 0;
    bool several_ = false;
};

} // namespace iv