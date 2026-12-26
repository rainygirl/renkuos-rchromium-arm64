# R Chromium -- arm64、x86_64

[English](README.md) | **日本語** | [한국어](README.ko.md)

64 ビット Haiku -- AArch64 (Apple Silicon やその他の arm64 マシン) と x86_64 --
でネイティブに動作する Chromium 154 です。戻る/進む/再読み込み、アドレス欄、
ブックマークからなる BeAPI ツールバー付きです。Noto Sans CJK、Noto Sans Arabic、
Noto Color Emoji を同梱しているので、日本語・韓国語・中国語・アラビア語のページと
カラー絵文字が追加フォントなしで表示されます。arm64 では RENKU arm64 イメージ
(TLSDESC ローダーパッチを適用した Haiku arm64) で動作し、素の Haiku arm64
イメージではロードできません。x86_64 では素の Haiku でそのまま動作します。

どちらのビルドもこのリポジトリから作ります。x86_64 ビルドは以前
[renkuos-rchromium-x86_64](https://github.com/rainygirl/renkuos-rchromium-x86_64)
にありました。32 ビット x86 は
[renkuos-rchromium-x86](https://github.com/rainygirl/renkuos-rchromium-x86) を
ご覧ください。ポートごとの機能の比較は [docs/PARITY.md](docs/PARITY.md) にあります。

![Haiku arm64 デスクトップで news.naver.com を描画する R Chromium](docs/images/screenshot-naver.png)

## x86_64 にインストール

```sh
pkgman add-repo https://pkgman.rainygirl.com/x86_64
pkgman install rchromium
```

再起動は不要です。pkgman が既存のリポジトリ項目を上書きするか尋ねたら yes と
答えてください。下の `sh install.sh` も同じことをし、実行したマシンに合う
リポジトリを選びます。ここから下のインストール手順は arm64 用です。

## pkgman でインストール (arm64)

R Chromium は `pkgman.rainygirl.com` パッケージリポジトリで公開しています。
デバイスで Terminal を開いて入力します:

```sh
pkgman add-repo https://pkgman.rainygirl.com/arm64
pkgman add-repo https://pkgman.rainygirl.com/arm64-system
pkgman install rchromium
```

**renku-arm64 のパッチセットで作った RENKU イメージ**では、修正がシステム
パッケージに入っている(`haiku_rchromium_fixes` を提供)ため、`arm64-system` は
追加しないでください。`pkgman install rchromium` だけで済み、再起動も不要です。
そこに `arm64-system` を追加すると、メディアスタックのないシステムパッケージに
置き換わります。

他の arm64 環境では、その後 **再起動** します。R Chromium には、RenkuOS nightly の arm64 イメージに
まだ入っていないカーネルとランタイムローダーの修正 2 つ (TLSDESC ローダーパッチと
`query-valid-pte` カーネルパッチ) が必要です。`arm64-system` リポジトリが両方を
含む `haiku` システムパッケージを公開しており、`pkgman install rchromium` が
依存関係として一緒に入れます。次回起動から有効になり、それまでは R Chromium が
`Troubles relocating: Bad data` で終了するか、カーネルがパニックします。

パッケージは約 150 MB なので、`/boot` にその分の空きが必要です。
`/boot/system/apps/RChromium/` にインストールされ、**Deskbar -> Applications**
に **R Chromium** が追加され、`rchromium` コマンドが使えるようになります。削除は
`pkgman uninstall rchromium` です。

`pkgman add-repo` が `Operation not supported` で失敗する場合、そのイメージは
ネットワークキットが TLS 対応なしでビルドされています (RenkuOS nightly の
minimum イメージがそうです)。このイメージは 1970-01-01 で起動するので、先に
時計を合わせてから HTTP のアドレスを使います:

```sh
date -u 091612002026        # MMDDhhmmYYYY、現在の UTC 時刻
yes | pkgman add-repo http://pkgman.rainygirl.com/arm64
yes | pkgman add-repo http://pkgman.rainygirl.com/arm64-system
pkgman install rchromium
```

インストール後に再起動します。このイメージは起動のたびに時計が 1970 に戻るので、
R Chromium を起動する前に時計を合わせてください。合わせないとすべての HTTPS
サイトが `ERR_CERT_DATE_INVALID` で失敗します。

`yes |` は、HTTPS の試行が失敗して残ったリポジトリ設定について pkgman が
「overwrite?」と尋ねるのに答えるためのものです。

## インストールスクリプトでインストール

`install.sh` は上のコマンドと同じことをします -- 時計が狂っていれば合わせ、
2 つのリポジトリを登録し (イメージに TLS がなければ HTTP に切り替え)、
`rchromium` をインストールし、システムパッケージが置き換わったら再起動を促します。
`sh`、`openssl`、`pkgman` だけで動くので minimum イメージでも使えます。
チェックアウトから:

```sh
sh install.sh
```

チェックアウトなしで使うには openssl で取得します (minimum イメージには curl、
wget、python3 がありません):

```sh
printf 'GET /rainygirl/renkuos-rchromium-arm64/main/install.sh HTTP/1.0\r\nHost: raw.githubusercontent.com\r\n\r\n' | openssl s_client -quiet -connect raw.githubusercontent.com:443 -servername raw.githubusercontent.com 2>/dev/null > /tmp/i.raw
{ while IFS= read -r l; do [ "$l" = $'\r' ] && break; done; cat; } < /tmp/i.raw > /tmp/install.sh
sh /tmp/install.sh
```

以前の tarball 方式は `sh install.sh --tarball` として残っています (python3 が
必要な `install.py` に委譲)。リリースを `~/config/non-packaged/apps/RChromium/`
に展開しますが、カーネルとローダーの修正は入りません。

## 実行

デスクトップの **R Chromium** をダブルクリックするか、**Deskbar -> Applications**
から選びます。Terminal からは:

```sh
rchromium https://news.naver.com
```

- **戻る / 進む / 再読み込み** -- 左側のアイコンボタン。ページ読み込み中は
  再読み込みが停止ボタンに変わります。
- **アドレス欄** -- URL を入力して Enter。`example.com` のように入力すると
  `https://example.com` を開きます。
- **星** -- 現在のページを日付グループ ("Today", ...) の下にブックマークします。
  ブックマーク済みのページでは押された状態 (金色) になり、もう一度押すと
  ブックマークを外します。
- **メニュー** -- 検索可能なブックマークウィンドウを開きます。項目を
  ダブルクリックすると開きます。**Default browser...** もここにあります (下記)。
- **ダウンロード** -- ファイルは `~/Downloads` に保存されます (同名があれば
  ` (1)` が付きます)。Downloads ウィンドウに進捗、速度、残り時間が表示され、
  Cancel、Show in folder、Clear finished があります。完了すると Tracker で
  そのフォルダが開きます。

### 既定のブラウザ

R Chromium が自分から既定のブラウザになることはありません。ほかのアプリ
(メール、Terminal の `open https://...`、R oca、文書の中のリンク) で開く
リンクと HTML ファイルを R Chromium で開くには、**メニュー -> Default
browser...** で **Make default** を選ぶか、`rchromium --default-browser on`
を実行します。もう一度開いて **Stop using R Chromium** を選ぶと
(または `rchromium --default-browser off`)、もとのアプリに、記録がなければ
WebPositive に戻します。`rchromium --default-browser status` は `on` か
`off` を表示します。

`application/x-vnd.Be.URL.http`、`application/x-vnd.Be.URL.https`、
`text/html` の優先アプリケーションを R Chromium にし (FileTypes で変えるのと
同じです)、リンクはランチャー (`application/x-vnd.rainygirl-RChromium`)、HTML
ファイルはその隣の **Open in R Chromium**
(`application/x-vnd.rainygirl-RChromium-open`) が受け取ります。Open in R
Chromium は Tracker や `open` が送るファイルをランチャーに渡す小さなアプリです。
もとのアプリは `~/config/settings/rchromium/default-browser` に
記録します。R Chromium がすでに動いていればリンクはその新しいウィンドウで
開き、動いていなければリンクを開いて起動します。

### 更新のお知らせ

R Chromium を起動すると、ランチャーがバックグラウンドで (1 日に 1 回まで)
パッケージリポジトリにこのアーキテクチャ向けの新しい `rchromium` があるかを
確かめ、あれば通知で知らせます。R AppMarket か `pkgman update rchromium` で
更新してください。起動は確認を待たず、ネットワークがなければ何も表示しません。
`curl`・`wget`・`python3` のいずれかと、パッケージからのインストールが必要です
(tarball のインストールには比べるパッケージのバージョンがありません)。
止めるには `~/config/settings/rchromium/launcher.conf` に `update_check=off` と
書くか、`RCH_UPDATE_CHECK=0` を設定します。最後に確かめた時刻は
`~/config/settings/rchromium/last-update-check` に残ります。

### メモリ不足の警告

R Chromium の実行中、ランチャーは 20 秒ごとに空きメモリを確かめます
(`sysinfo -mem`)。256 MB を下回ると通知を出し、システムのメモリが尽きる前に
ウィンドウを閉じられるようにします。警告は一度だけで、空きメモリが基準の 1.5 倍
より上に戻ってから再び警告します。監視はブラウザーと一緒に終わり、使うメモリは
1 MB 未満です。

止めるには `~/config/settings/rchromium/launcher.conf` に `memory_warning=off`、
基準を変えるには `memory_warning_mb=400` のように MB で書きます。1 回だけなら
`RCH_MEMORY_WARNING=0` と `RCH_MEMORY_WARNING_MB=<MB>` を設定します。

### メモリが少ないとき

空きメモリが減ると、R Chromium は Chrome と同じように自分でメモリを空けます。

- 空きが RAM の 25 % を下回ると、ページは作り直せるもの (キャッシュした画像と
  フォント、JavaScript のガベージ、戻る/進むのキャッシュ) を手放します。
- 12 % を下回ると、いちばん長く後ろにあったウィンドウのページも破棄します
  (そのウィンドウが 5 分以上使われていない場合)。ページを閉じてメモリを空け、
  ウィンドウは残します。タイトルに "(unloaded to free memory)" が付き、どの
  ページかを通知します。そのウィンドウに切り替えるとページを読み込み直します
  (Chrome と同じく、フォームの入力内容とスクロール位置は失われます)。使って
  いるウィンドウ、音を出しているページ、読み込み中のページは破棄せず、破棄は
  30 秒に 1 ウィンドウまでです。

```
memory_pressure=30,15    # launcher.conf: RAM に対する空きの割合 % (既定 25,12)
memory_pressure=off      # メモリプレッシャーへの対応をしない
discard_after_min=10     # 10 分以上使っていないウィンドウだけを破棄 (既定 5)
discard_after_min=off    # キャッシュは空けるが、ウィンドウは破棄しない
```

1 回だけなら `RCH_MEMORY_PRESSURE` と `RCH_DISCARD_AFTER_MIN` を使います。
インストールした Web アプリは既定値を使います。

### ディスク使用量

ページのキャッシュとスクリプトのキャッシュは、それぞれディスクに合った上限に
保たれます。プロファイルのあるボリュームの空きが 4 GB 未満なら 64 MB、それ以外
は 256 MB です (Chromium に任せるとページのキャッシュだけで 320 MB まで使います)。
キャッシュが上限の 2 倍を超えて育っていれば (以前の版など)、ランチャーが
ブラウザーを起動する前に空にします。

```
disk_cache_mb=128        # launcher.conf: MB 単位の固定の上限
disk_cache_mb=auto       # 空き容量から 64 または 256 MB (既定)
disk_cache_mb=off        # Chromium 自身のサイズ、空にしない
```

1 回だけなら `RCH_DISK_CACHE_MB=<MB>` を設定します。

すぐに容量を空けるには、R Chromium のウィンドウ (インストールした Web アプリ
を含む) をすべて閉じてから次を実行します。

```sh
rchromium --clean-profile
```

プロファイル (`~/config/settings/content_shell`、または後ろに指定した
ディレクトリ) のキャッシュ -- ページ・スクリプト・GPU のキャッシュ、Service
Worker のキャッシュ、残った blob ファイル -- を削除し、空いた容量を表示します。
Cookie、履歴、ブックマーク、サイトのデータ、拡張機能、設定には触れません。
R Chromium の実行中は何も削除しません。

## アンインストール

```sh
pkgman uninstall rchromium
```

または `sh install.sh --uninstall`。パッチ済みの `haiku` システムパッケージは
そのまま残ります。元のパッケージの上位互換です。

## 拡張機能

Chrome 拡張 (Manifest V3) は、プロファイルの `Extensions` フォルダー
(`~/config/settings/content_shell/Extensions`) から読み込みます。展開した拡張
1 つがフォルダー 1 つです。`--load-extension=<dir>` で 1 回だけ読み込むこともできます。
action のある拡張はツールバーにボタンが付き、バッジとポップアップも出ます。Brave
Shields の広告ブロックをテストしました。動くものと省いたものは
[docs/EXTENSIONS.md](docs/EXTENSIONS.md) にあります。

ページはそれぞれのプロセスで描画され、そのプロセスは Web コンテンツを扱う前に root
権限を手放します ([docs/SANDBOX.md](docs/SANDBOX.md))。乗っ取られたページがユーザーの
ファイルを書き込むことはできませんが、完全なサンドボックスではありません。

## 貢献者

ソースからのビルド方法は [BUILDING.md](BUILDING.md)（英語）を参照してください。

- [idumych](https://github.com/idumych) -- 拡張機能、レンダラーのサンドボックス、
  マルチプロセス、アラビア語とカラー絵文字のフォント、x86_64 Linux ホストでのビルド

## AI 利用について

このプログラムは Claude と一緒に作成しました。
