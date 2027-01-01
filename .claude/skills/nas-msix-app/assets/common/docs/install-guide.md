# インストールと更新の手順

対象: 開発PCでパッケージを作る人。利用者向けの手順は `packaging/利用者向けの手順.txt` を元に作り、NAS に置く。

## 1. 証明書を作る(開発PC、最初の1回)

PowerShell で実行する。管理者権限は要らない。秘密鍵は取り出せないので、この開発PCでしか署名できない。

```powershell
$cert = New-SelfSignedCertificate -Type Custom -Subject 'CN=@@NAME@@' -FriendlyName '@@NAME@@' `
  -KeyUsage DigitalSignature -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddYears(10) `
  -CertStoreLocation Cert:\CurrentUser\My `
  -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
Export-Certificate -Cert $cert -FilePath "$HOME\Desktop\@@NAME@@.cer"
$cert.Thumbprint
```

`@@NAME@@.cer` は公開してよい証明書で、秘密鍵を含まない。拇印(Thumbprint)は、次からの手順で使う。

開発PCが壊れて鍵を失ったら、同じ名前で作り直し、利用PCに登録し直す。

## 2. リリースを作る(リリースごと)

1. `@@VERSION_FILE@@` の版を上げ、`CHANGELOG.md` に `## 1.2.3` の見出しと内容を書いて、`main` へ入れる。
2. `powershell -File scripts/release.ps1 -Tag v1.2.3 -CheckOnly` で確かめる。
3. 承認の後に、`v1.2.3` のタグを push する。GitHub が下書きのリリースを作る。タグと版が違うとき、変更履歴に説明がないとき、`main` にないコミットのときは止まる。
4. クラッシュの調査に使うファイル(PDB)を保管する。GitHub では90日で消える。

   ```powershell
   $version = '1.2.3'
   $run = gh run list --workflow release.yml --branch "v$version" --status success --limit 1 --json databaseId --jq '.[0].databaseId'
   gh run download $run --name symbols --dir "<保管するフォルダー>\$version"
   ```

5. 下書きの ZIP のアプリが起動するか、人が確かめる。
6. 承認の後に公開する: `gh release edit "v$version" --draft=false`。公開したタグと配布物は差し替えない。問題があれば、新しい版を出す。

## 3. パッケージを作る(公開した後)

公開した ZIP をダウンロードし、SHA-256 を確かめてから使う。

```powershell
$work = "build\release-$version"
gh release download "v$version" --dir "$work\download"
$zip = "$work\download\@@NAME@@-$version-win-x64.zip"
if ((Get-FileHash $zip).Hash -ne (Get-Content "$zip.sha256").Split(' ')[0]) { throw 'SHA-256 が一致しない' }
Expand-Archive $zip "$work\files"
powershell -File scripts\package.ps1 -Binary "$work\files\@@NAME@@.exe" -Location <NASのフォルダー> -OutputFolder "$work\package" -Thumbprint <拇印>
```

`@@NAME@@_<版>.0.msix` と `@@NAME@@.appinstaller` ができる。NAS には書き込まない。

`-Location` は、アプリが新しい版を探す場所としてパッケージに書き込まれる。後で変えるときは、新しい場所を指定したパッケージを、前の場所にも1回置く。

## 4. NAS に置く(承認の後)

1. `.msix` をコピーする。以前の `.msix` は、上書きも削除もしない。
2. **最後に** `@@NAME@@.appinstaller` を上書きする。先に変えると、まだない `.msix` を案内してしまう。

最初の1回は、`@@NAME@@.cer` と利用者向けの手順も置く。

## 5. 利用PCで確かめる

1. 起動すると新しい版の知らせが出る。
2. 「更新」で入れ替わり、版が変わる。
3. 設定と保存データが残っている。
