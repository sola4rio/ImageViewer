# インストールと更新の手順

対象: 開発PCでパッケージを作る人と、利用PCにインストールする人。

**実際の NAS と利用PCでは、まだ確かめていない。** 開発PCでは、試作のアプリで一通り確かめた([結果](plan-distribution.md#8-段階0の結果2026-12-31))。段階4で確かめ、違いがあれば直す。

## 1. 証明書を作る(開発PC、最初の1回)

PowerShell で実行する。管理者権限は要らない。秘密鍵は取り出せないので、この開発PCでしか署名できない。

```powershell
$cert = New-SelfSignedCertificate -Type Custom -Subject 'CN=ImageViewer' -FriendlyName 'ImageViewer' `
  -KeyUsage DigitalSignature -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddYears(10) `
  -CertStoreLocation Cert:\CurrentUser\My `
  -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
Export-Certificate -Cert $cert -FilePath "$HOME\Desktop\ImageViewer.cer"
$cert.Thumbprint
```

`ImageViewer.cer` は公開してよい証明書で、秘密鍵を含まない。表示された拇印(Thumbprint)は、次の手順で使う。

開発PCが壊れて鍵を失ったら、同じ手順で作り直し、2 をもう一度行う。

## 2. 証明書を登録する(利用PC、最初の1回)

管理者権限が要る。

1. `ImageViewer.cer` を利用PCにコピーして開き、「証明書のインストール」を押す。
2. 「ローカル コンピューター」を選ぶ。
3. 「証明書をすべて次のストアに配置する」を選び、「参照」から「信頼されたユーザー」を選ぶ。「信頼されたルート証明機関」には入れない。

## 3. パッケージを作る(開発PC、リリースごと)

`CHANGELOG.md` の `Unreleased` を `## 1.2.3 - 2027-01-02` のような見出しに変え、版と一緒に `main` へ入れてから、承認の後に `v1.2.3` のタグを push する。GitHub が下書きのリリースを作る。タグと版が違うとき、`CHANGELOG.md` にその版の説明がないとき、`main` にないコミットのときは止まる。

下書きができたら、クラッシュの調査に使うファイル(PDB)を保管する。GitHub では90日で消える。

```powershell
$version = '1.2.3'
$env:GH_REPO = 'sola4rio/ImageViewer' # git にパスが通っていなくても、gh が使えるようにする
$run = gh run list --workflow release.yml --branch "v$version" --status success --limit 1 --json databaseId --jq '.[0].databaseId'
gh run download $run --name symbols --dir "<保管するフォルダー>\$version"
```

公開した後に ZIP をダウンロードし、SHA-256 を確かめてから、中の `ImageViewer.exe` を使う。

```powershell
gh release download "v$version" --dir build\download
$zip = "build\download\ImageViewer-$version-win-x64.zip"
if ((Get-FileHash $zip).Hash -ne (Get-Content "$zip.sha256").Split(' ')[0]) { throw 'SHA-256 が一致しない' }
Expand-Archive $zip build\download\files
```

```powershell
scripts\package.ps1 -Binary build\download\files\ImageViewer.exe -Location \\NAS\Apps\ImageViewer -OutputFolder build\package -Thumbprint <拇印>
```

`ImageViewer_<版>.0.msix` と `ImageViewer.appinstaller` ができる。NAS には書き込まない。

`-Location` は、アプリが新しい版を探す場所としてパッケージに書き込まれる。後で変えるときは、新しい場所を指定したパッケージを、前の場所にも1回置く。

## 4. NAS に置く(リリースごと、承認の後)

1. `.msix` をコピーする。以前の `.msix` は、上書きも削除もしない。
2. **最後に** `ImageViewer.appinstaller` を上書きする。

## 5. インストールする(利用PC、最初の1回)

NAS の `ImageViewer.appinstaller` を開き、「インストール」を押す。スタートメニューの「ImageViewer」から起動する。

画面に「すべてのシステム リソースを使用する」「アンインストールしても消えないファイルを書く」という意味の説明が出るが、どちらも想定どおり。

インストールせずに使っていた版の記録(一覧、評価、設定、複製)は、そのまま引き継ぐ。

## 6. 更新する(利用PC)

1. アプリを起動すると、新しい版があれば帯で知らせる。「更新」を押す。「後で」を押したときは、設定画面の「更新」からでもできる。
2. アプリ インストーラーの画面で「更新」を押す。アプリが閉じ、入れ替わってから起動する。

## 7. アンインストールする

1. 手元の複製も消すときは、先にアプリの設定画面で「複製をすべて削除」を押す。
2. Windows の「設定」→「アプリ」から ImageViewer を削除する。
3. 一覧、評価、設定、ログは残る。これも消すときは、エクスプローラーのアドレス欄に `%LOCALAPPDATA%\ImageViewer` と入力して開き、中身を消す。複製の保存先を変えていれば、そのフォルダーも見る。
