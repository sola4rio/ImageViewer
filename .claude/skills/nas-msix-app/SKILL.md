---
name: nas-msix-app
description: Windows デスクトップアプリ(C++/Win32、.NET など)を、NAS や共有フォルダーからインストールして更新できる形で作り、配布する。自己署名の MSIX と .appinstaller、アプリ内の「新しい版があります」の知らせ、タグから下書きリリースを作る GitHub Actions、証明書と利用者向けの手順書をひな形から用意する。「NASから配布したい」「社内や家のPCに配るアプリ」「ImageViewer と同じ配布形式で」「インストーラーや自動更新を付けたい」「ClickOnce のような更新」「MSIX / App Installer / appinstaller」「新しい版をリリースして NAS に置いて」など、Windows アプリの新規作成、配布、更新、リリースの話が出たら、形式の名前が出ていなくても使う。Use for Windows apps distributed as sideloaded MSIX from a file share. Microsoft Store での公開、Web アプリ、スマートフォンのアプリには使わない。
---

# NAS から配布する Windows アプリ

利用者は NAS の `.appinstaller` を1回開いてインストールする。次からは、アプリが起動時に新しい版を見つけて知らせ、利用者がボタンを押したときだけ更新する。開発者は、タグを push すれば GitHub で配布物ができ、手元で署名して NAS に置く。

```
タグ vX.Y.Z → GitHub Actions(ビルド、テスト、ZIP、SHA-256、下書き) → 人が起動を確認 → 公開
  → 開発PCで MSIX を作って署名 → NAS に .msix → 最後に .appinstaller → アプリが知らせる
```

この形は ImageViewer(C++/Win32、Windows 11)で、インストールから更新まで実際に確かめた。.NET 用のひな形は、コードとパッケージ作成だけを試したもので、実際の .NET アプリでの配布は未確認。.NET で使うときは、利用者にそう伝え、最初のリリースを試用版にして更新まで確かめる。

## どこから始めるか

| 状況 | 進め方 |
|---|---|
| 新しいアプリを作る | 先に普通のアプリとして仕様と骨組みを作る。下の「決めること」は最初に聞き、実装の初めに 1 を済ませる |
| 既にあるアプリに付ける | 1 から |
| 仕組みはあり、新しい版を出す | 3。そのプロジェクトの `docs/install-guide.md` を正とする |
| インストールか更新が失敗する | [references/pitfalls.md](references/pitfalls.md) |

プロジェクトに CLAUDE.md があれば、その手順(ブランチ、PR、承認)に従う。

## 決めること

既定でよいものは聞かず、次のうち分からないものだけをまとめて聞く。

- **名前(英数字):** パッケージ、`<名前>.exe`、証明書の共通の名前。**最初の公開後は変えられない。** 変えると Windows が別のアプリとして扱い、更新できなくなる。表示名は日本語でもよい。
- **NAS のフォルダー:** 利用PCから見える `\\サーバー\共有\…` の形。パッケージを作るときまでに分かればよい。
- **リポジトリ:** GitHub Actions を使う前提。使わない場合は、`release.yml` の代わりに同じコマンドを手元で順に実行する。
- **保存データの場所:** 既定は `%LOCALAPPDATA%\<名前>`。

利用者が別の方法を望まないかぎり、次の方針を変えない。どれも理由がある。

- 自動では更新しない。使っている途中や、知らないうちに版が変わらないようにするため。
- 署名は開発PCだけで行い、秘密鍵は取り出せない設定にする。GitHub に鍵を預けなければ、漏れる場所が1つ減る。
- 保存データは通常の `%LOCALAPPDATA%` に置く。MSIX の既定では専用の場所に移され、アンインストールで消える。
- NAS の場所はパッケージを作るときに渡し、ソースと Git に入れない。

## 1. 仕組みを入れる

前提: Windows SDK、Git、GitHub CLI。アプリは x64 で、ファイルのバージョン情報(C++ は `VERSIONINFO`、.NET は `<Version>`)を持ち、版は1か所で決まること。足りなければ先に直す。スクリプトは、この版とタグと変更履歴の一致を検査する。

```powershell
powershell -ExecutionPolicy Bypass -File <この Skill>\scripts\new-distribution.ps1 -Project <プロジェクト> -Name MyApp -DisplayName 'マイアプリ' -Kind cmake -Binary build/release/src/Release/MyApp.exe -UpdateCode src/update
```

- `-Kind` は `cmake` か `dotnet`。ほかのビルドでは近いほうを選び、`-VersionFile`、`-VersionPattern`、`-BuildCommand`、`-Binary` を渡す。
- `-BuildCommand` にはテストの実行も含める。`dotnet` の既定は発行だけなので、テストがあれば加える。複数のコマンドは、途中の失敗で止まる形にする。
- `-WholeFolder`: `.exe` のほかに DLL などが要るとき。**`-Binary` のフォルダーの中身をすべて配る**ので、発行専用のフォルダーを指定する。
- `-Runner`: 開発PCと同じ Visual Studio が入ったものを選ぶ。
- 既にあるファイルは上書きしない。重なったら、止まって一覧を出す。

書き出した後に行うこと:

1. **アイコン:** 512×512 以上の正方形の PNG を用意し、`scripts\make-icons.ps1 -Source icon.png -Ico <アプリの .ico>` を実行する。ないとパッケージを作れない。デザインの希望がなければ、単純な図形で作って利用者に見せる。
2. **`CHANGELOG.md`:** なければ作る。`## X.Y.Z` の見出しの中身が、そのままリリースの説明になる。
3. **`.gitignore`:** `/build/`、`*.pfx`、`*.p12`、`*.key`、`*.cer` を足す。
4. **テスト:** `tests\package\package_test.ps1` と `release_test.ps1` を、ビルドしたアプリで実行し、ふだんのテスト(CTest や CI)にも加える。配布の間違いは公開するまで気づきにくいため。

   ```powershell
   powershell -File tests\package\package_test.ps1 -Binary <exe> -Version 0.9.0
   powershell -File tests\package\release_test.ps1 -Binary <exe> -Symbols <pdb> -Version 0.9.0
   ```

5. **対象の Windows:** `packaging\AppxManifest.xml` の `MinVersion` は Windows 10 22H2。違えば直す。

## 2. 更新の知らせをアプリに入れる

`-UpdateCode` で書き出したコードは、版の比較、`.appinstaller` の読み取り、更新の画面を開く処理だけを持つ。画面と終了の処理は、アプリごとに作る。**実装の前に [references/app-side.md](references/app-side.md) を読む。** とくに、更新で閉じられるときの保存を忘れると、利用者のデータを失う。

## 3. リリースする

手順とコマンドは、書き出した `docs/install-guide.md` にある。順番に意味があるので、飛ばしたり入れ替えたりしない。

**次の操作は、それぞれ利用者の許可を得てから行う。** 外から見えるか、取り消せないため。まとめて許可を求めてもよいが、対象を具体的に書く。

- 証明書の作成と、利用PCへの登録(登録は管理者権限が要るので人が行う)
- タグの push
- リリースの公開。下書きのアプリが起動することを、先に人に確かめてもらう
- NAS への配置。`.appinstaller` を上書きした時点で、利用者に知らせが出る

最初の配布では、0.9.0 をインストールした後に、**動作の同じ 0.9.1 を出して更新を試す**。更新の仕組みの不具合は、配った後では、その仕組みを使って直せない。両方とも問題がなければ 1.0.0 に進む。

NAS に置くときに確かめること:
- 同じ版の `.msix` がまだない。
- コピー後の SHA-256 が手元と一致する。一致してから `.appinstaller` を上書きする。
- 以前の `.msix` と `.cer` が変わっていない。

最初の配布では `packaging\利用者向けの手順.txt` の【】を埋め、アプリに合わせて直し、NAS に置く。埋めたものは Git に入れない。

## 終わったら

行ったこと、確かめたこと、確かめていないことを分けて伝える。利用PCでのインストールと更新は人にしかできないので、操作と、見えるはずの結果を書いて頼む。
