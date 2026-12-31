# 開発の引き継ぎ

- 更新日: 2027-01-01
- 対象: 新しいセッションで開発を続ける Claude と、開発する人
- 規則は `CLAUDE.md` を正とする。ここには、その規則を実行するために要る環境の情報と、これまでに分かったことを書く

## 1. 今の状態

- 1.0.0 を公開し、NAS から利用PCに配布した。利用PCで更新できることも確かめた。
- 最初の計画(`docs/plan-*.md`)はすべて終わった。計画書は、決めた理由を調べるために残している。
- 今後は、利用者から届く不具合と要望を1件ずつ直し、まとまったら新しい版を出す。残っている作業は、GitHub の Issue と PR で確かめる。
- 公開後に回した目視確認の項目は `docs/visual-checks.md` にある。

## 2. 開発PCの環境

`git`、`gh`、`cmake`、`ctest` は PATH にない。`pwsh`(PowerShell 7)はなく、Windows PowerShell 5.1 を使う。コマンドの前に、次を実行する。

```powershell
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath
$ide = "$vs\Common7\IDE\CommonExtensions\Microsoft"
$env:Path = "$ide\TeamFoundation\Team Explorer\Git\cmd;$ide\CMake\CMake\bin;$env:ProgramFiles\GitHub CLI;$env:Path"
$env:GH_REPO = 'sola4rio/ImageViewer'
[Console]::OutputEncoding = [Text.Encoding]::UTF8
```

push には、GitHub CLI のログインを使う。

```powershell
$c = 'credential.https://github.com.helper'
git -c "$c=" -c "$c=!gh auth git-credential" push -u origin <ブランチ>
```

- 「スクリプトの実行が無効」と出て止まるときは、`powershell -ExecutionPolicy Bypass -File …` とする。
- `scripts/` と `prototype/` の `.ps1` は ASCII だけで書く。5.1 は、BOM のないファイルを ANSI として読む。
- ctest から動かすスクリプトでは、`Get-FileHash` と `Compress-Archive` を使わない。PowerShell 7 から 5.1 を起動すると見つからない。

## 3. テストと計測

- **UIテスト:** 実行中は、マウスとキーボードに触らない。フォーカス、キーボード、メニュー、ダイアログ、タスクバーのテストは1件ずつ動かす。ほかは、`-R` で組に分ければ同時に動かせる。
- **テストの追加:** 行の先頭に `TEST(名前)` と書けば、ctest に自動で登録される。
- **計測:** `perf.ps1` は約9分、`stress.ps1` は約5分かかる。先に Release をビルドし、2つを同時に動かさず、計測中はビルドもしない。結果は `docs/perf/` にできる。
- **CI:** PR と `main` への push で、debug、release、asan を実行する(約5分)。`docs/` と `.md` だけの変更では動かない。UIテスト、性能計測、負荷試験は CI にないので、手元で行う。

### まれに失敗するテスト

次のテストは、過去にまれに失敗した。失敗したら、変更が原因でないことを確かめてから、もう一度実行する。続けて失敗したら、不具合として調べる。

- `SettingsAreSavedSeparately`(CI の asan で1回。終了時の保存の制限時間を疑っているが、未確認)
- `PositionSurvivesForcedExit`、`ClearingCanBeCancelled`、`ClearedFoldersAreCopiedAfterReopening`、`ClosingStopsClearing`、`CopiesInUseAreClearedLater`、`AuthenticationFailureIsNotRepeated`、`FullLogContinuesInNextFile`

## 4. PR、マージ、確認用の版

- マージは、確かめたコミットを指定して行う: `gh pr merge <番号> --merge --match-head-commit <コミット>`。マージ後の `main` の CI も確かめる。
- 既存のテストを変えたときは、理由を PR に書き、マージの許可を求めるときに伝える。
- 人に確認を頼むときは、Release の `ImageViewer.exe` を `build\check\<短いコミット>\` にコピーし、その場所を伝える。`build\release` は、次のビルドで置き換わる。

## 5. リリース

順番は `CLAUDE.md` の「リリース」、コマンドは `docs/install-guide.md` を見る。補足:

- 版は `CMakeLists.txt` を変え、`CHANGELOG.md` に `## X.Y.Z` の見出しを作る。タグの前に `powershell -File scripts/release.ps1 -Tag vX.Y.Z -CheckOnly` で確かめる。
- PDB は `ドキュメント\ImageViewer-symbols\<版>` に保管する。
- 公開した ZIP の展開とパッケージの作成には `build\release-<版>\` を使っている。
- **NAS の場所は Git に入れない。** 前の版の `build\release-<版>\package\ImageViewer.appinstaller` に書かれている。なければ利用者に聞く。
- 署名の証明書は、開発PCの `Cert:\CurrentUser\My` にある `CN=ImageViewer`(2037-01-01 まで)。秘密鍵は取り出せない。
- 開発PCで署名を調べると `UnknownError`(信頼されていないルート)になる。証明書を利用PCにだけ登録しているためで、正常。

## 6. 調べて分かったこと

- 画像のフォルダーを開いて閉じるたびに、メモリが少し増える。Windows の画像部品(WIC)が、使ったスレッドの終了ごとに約300バイト残すためで、アプリの漏れではない。直さないと決めた。
- PDF の開閉を繰り返すと、USER ハンドルが1つ増えることがある。1,200回繰り返しても増え続けない(`docs/perf/2026-12-31-pdf-check.md`)。
- 1.0.0 の前の計測の評価は `docs/perf/2027-01-01-before-1.0.0.md`。次に比べるときの基準にする。
- NAS の認証が切れた状態での起動は、実際の NAS では確かめていない。
