# Linux で Mozc Korean を Fcitx5 に追加する

Debian 13 と Fcitx5 5.1.12 を対象にした手順。入力メソッドの表示名は **Mozc Korean**、識別子は `mozc-ko`。Fcitx5 アドオンはユーザー権限で起動した `mozc-ko-server` に接続する。サーバーは韓国語専用の IPC エンドポイントを開き、Windows TSF と同じ `KoreanSession` を入力コンテキストごとに使う。日本語 Mozc のエンドポイントと併用できる。

## ビルドと直接インストール

WSL では Linux 側のファイルシステム上のチェックアウトでビルドする。Bazelisk はリポジトリの設定で Bazel 9.0.2 を選ぶ。以下のコマンドはリポジトリのルートから実行する。

```sh
sudo apt install build-essential clang pkgconf libfcitx5core-dev fcitx5-modules-dev libicu-dev python3 zip unzip fcitx5 hicolor-icon-theme
make -C packaging/linux build
sudo make -C packaging/linux install
```

`fcitx5-modules-dev` はアドオンの通知処理に必要な `Fcitx5Module.pc` とヘッダーを提供する。`make install` はビルド済みのファイルをインストールする。`DESTDIR` を使うと他のディレクトリにインストールできる。Fcitx5 のアドオンとデータのパスは `Fcitx5Core.pc` の `libdir` と `prefix` から取得する。システムの Fcitx5 と、使用するアプリ用のフロントエンドをインストールしておく。 [Fcitx5 のアドオン配置](https://fcitx-im.org/wiki/Develop_an_simple_input_method)

## Debian / Ubuntu

対象ディストリビューション上でビルドすると、その環境の Fcitx5・ICU などに対応する共有ライブラリ依存関係が `.deb` に入る。`VERSION` はパッケージの版を指定する。 `OUT_DIR` には絶対パスを指定する。 [Debian の共有ライブラリ依存関係](https://www.debian.org/doc/debian-policy/ch-sharedlibs.html)

```sh
sudo apt install dpkg-dev
make -C packaging/linux deb VERSION=0.1.0-2 OUT_DIR="$PWD"
sudo apt install "./fcitx5-mozc-ko_0.1.0-2_$(dpkg --print-architecture).deb"
```

## Arch Linux

`base-devel` をインストールし、通常ユーザーで実行する。`PKGBUILD` はローカルのプライベートリポジトリから実行時の `HEAD` を固定してビルドする。含めたい変更は先にコミットする。 [PKGBUILD(5)](https://man.archlinux.org/man/PKGBUILD.5)

```sh
cd packaging/linux
makepkg -si
```

## 削除とパッケージ版への移行

直接インストール版から移行するときは、デスクトップの自動起動やユーザーサービスに登録したサーバーを停止し、その登録を無効にする。手動起動していた場合は起動元の端末で `Ctrl+C` を押す。旧版の起動コマンドは `/usr/local/lib/mozc-ko/mozc_server --fcitx5_korean`。同じプロファイルを使うサーバーが残っていると、新しいサーバーは IPC ソケットを開けない。

```sh
pgrep -a -u "$(id -u)" -f 'mozc-ko-server|mozc_server.*--fcitx5_korean'
```

プロセスが表示されたら、韓国語用と確認できた PID を通常ユーザーで停止してから削除する。削除にはインストール時と同じ Fcitx5 の `pkg-config` 設定を使う。

```sh
sudo make -C packaging/linux uninstall
```

この削除ターゲットは旧手順で配置したファイルにも対応し、Mozc のプロファイル、設定、辞書、学習履歴を保持する。その後に `apt` または `makepkg -si` で導入し、自動起動を使う場合は `mozc-ko-server` を登録する。パッケージで導入済みの版は `apt remove fcitx5-mozc-ko` または `pacman -R fcitx5-mozc-ko` で削除する。

## 起動と確認

セッションの通常ユーザーとして `mozc-ko-server` を起動したままにする。常用する場合はデスクトップの自動起動に `mozc-ko-server` を追加できる。サーバーとアドオンは同じユーザーと Mozc プロファイルの環境で実行する。直接インストール・パッケージのどちらで更新する場合も、アドオンとサーバーを同じビルドから更新し、両方を再起動する。初回は Fcitx5 を再起動し、設定で **Mozc Korean** を入力メソッドに追加する。 [Fcitx5 の入力メソッド追加手順](https://fcitx-im.org/wiki/Input_method_engines)

ヘッドレス試験は一時プロファイルで Fcitx5 の testfrontend とテスト用 UI を起動し、物理キーイベント、候補 UI、IPC、commit を検証する。機能試験では処理時間に余裕を持たせ、通常の 15 ms のキー IPC 期限は停止したサーバーを使う専用試験で確認する。2벌식の `r`、`k` で合成した「가」は最初の Enter で確定し、次の Enter はアプリに届く。漢字変換を明示的に開始すると、Enter は画面の候補を確定する。Debian では `fcitx5 fcitx5-modules fcitx5-modules-dev` を入れて実行する。 [Fcitx5 testfrontend](https://github.com/fcitx/fcitx5/blob/5.1.12/testing/testfrontend/testfrontend.cpp)

```sh
bash src/unix/fcitx5/test_linux.sh --nocache_test_results

# ビルド済みの Debian パッケージから同じテストを実行する。
stage=$(mktemp -d)
dpkg-deb -x "./fcitx5-mozc-ko_0.1.0-2_$(dpkg --print-architecture).deb" "$stage"
bash src/unix/fcitx5/headless_test.sh "$stage"
```

パッケージの配置、削除、オフラインライセンス、必須ファイルの欠落を検証するには、Debian のビルド環境で `bash packaging/linux/test-packaging.sh` を実行する。この試験は、展開や設定が途中のパッケージが所有するファイルも直接削除から保護されることを検証する。

配布物には BSD-3-Clause の独自アドオン・設定・アイコン、CC0 の AppStream メタデータ、韓国語専用サーバーとライセンス文書を収録する。Fcitx5 の共有ライブラリはディストリビューションから導入する。組み込みデータと静的ライブラリのライセンスは NOTICE を参照。 [NOTICE](../packaging/linux/NOTICE) · [比較対象の LGPL 版 Fcitx Mozc エンジン](https://github.com/fcitx/mozc/blob/a62e5979ba7ed185aec0d6bc8d3c3ea5c0f2eedb/src/unix/fcitx5/mozc_engine.cc) · [アイコンテーマ仕様](https://specifications.freedesktop.org/icon-theme-spec/latest/) · [AppStream のアドオン仕様](https://www.freedesktop.org/software/appstream/docs/sect-Metadata-Addon.html)

2벌식の物理キーと漢字候補の参照資料は libhangul のデータと ibus-hangul、kime、Nabi、날개셋 の公開資料。確定と改行のタイミングは Mozc Korean の現行セッション仕様をテストする。 [libhangul 漢字データ](https://github.com/libhangul/libhangul/blob/main/data/hanja/hanja.txt) · [ibus-hangul の 2벌식入力例](https://github.com/libhangul/ibus-hangul/issues/138) · [kime の配列設定](https://github.com/Riey/kime/blob/develop/docs/CONFIGURATION.md) · [Nabi](https://github.com/libhangul/nabi) · [날개셋 作者の漢字候補 UI 解説](https://moogi.new21.org/tc/729?category=0)

### キー IPC の期限計測

Debian 13 WSL 2、Fcitx 5.1.12、Clang 19.1.7、Bazel 9.0.2 の `-c opt` ビルドで計測した。各条件で `MOZC_KO_TEST_RELAXED_TIMING=0` を指定し、新しいサーバーとプロファイルで CPU 2 固定と固定なしを交互に45回ずつ実行した。

| キー IPC の期限 | プロキシで追加した遅延 | CPU 2 固定 | 固定なし |
| --- | ---: | ---: | ---: |
| 10 ms | 6 ms | 45/45 | 29/45 |
| 12 ms | 6 ms | 45/45 | 36/45 |
| 15 ms | 6 ms | 45/45 | 43/45 |
| 15 ms（採用） | 10 ms | 45/45 | 42/45 |

固定なしで通常入力のタイムアウトが続いた 10 ms と 12 ms の結果から、期限を 15 ms にした。最終試験の失敗3回は、通常合成での予期しない確定、10 ms の遅延を入れた合成、ウォーム入力でのキー未消費が各1回だった。成功回でのウォーム入力の p95・p99 の中央値は、固定時が 46・80 µs、固定なしが 154・590 µs だった。

`SIGSTOP` 中の初回キーは 15.25–15.59 ms、後続7キーは合計 41–141 µs だった（両条件で停止試験まで到達した88回）。変更前の 25 ms 設定では、同じ停止条件で8キー連続の待ち時間が合計 202.59 ms だった。現在は初回タイムアウト後、打鍵がなくても Fcitx のイベントループから復旧を確認し、サーバーから返信が届いたらキー IPC を再開する。

## 入力と設定

- 既定では 한/영 キーまたは右 Alt で韓英を切り替える。設定で `한/영`、右 Alt、Shift+Space、右 Ctrl から複数選べる。Dubeolsik では物理キー `r`、`k` で「가」を合成する。`Backspace` で直前の合成を戻し、`Space` で「가 」を確定する。
- 漢字キーまたは右 Ctrl で読みを変換する。Fcitx5 の候補一覧で矢印、`PageUp`、`PageDown`、数字、クリックが使える。`Enter` で確定し、`Esc` で候補を閉じる。「가」の変換を、未確定の状態と確定後の選択範囲の両方で確認できる。
- 韓国語の補完は `Tab` で候補を有効化し、`Enter` または数字キーで採用できる。英数モードで誤って入力した `gksrmf` を直すときは、その語の末尾で `Ctrl+Shift+F12` を押し、候補の「한글」を選ぶ。

`fcitx5-configtool` の **アドオン → Mozc Korean → 設定** で変更できる。**Hangul layout** から 두벌식、세벌식 390、세벌식 최종、옛한글 用の2配列、신세벌식 P2、신세벌식 2012、갈마들이 공세벌식 3-2014、국규건반 を選べる。모아치기 を使う場合は **Jamo input order** で **Fill empty positions (모아치기)** を選ぶ。既定では初声・中声・終声の順に合成する。

単独字母の表示・確定形式と合成の各スイッチも調整できる。切替キーと右 Ctrl の漢字変換代替キーを個別に無効化できる。右 Ctrl を切替キーに選ぶと、右 Ctrl の漢字変換より優先される。誤打訂正と候補学習は既定でオフ。漢字の選択学習は独立した設定で、既定でオン。

ユーザー配列は Mozc Korean の Fcitx5 設定で選べる。[ユーザー配列の作成とインポート（韓国語）](custom-layouts-ko.md)

適用すると、表示中の候補が閉じて新しい設定が次の打鍵に反映される。配列や合成の設定を変えると、現在の未確定文字は変更前の設定で確定する。`no_space_mode` を有効にすると Linux でも無空白入力の自動空白プレビュー、Backspace による自動空白の取消し、境界学習を使える。分節キャレット編集と `no_space_keys`・`no_space_toggle` は Windows TSF 専用。

履歴ポリシーの **Read existing Hanja history only** は既存の漢字順位を読み取り、学習と提案を停止する。**Disable suggestions and history** または **Incognito mode** では提案と漢字履歴を使わず、漢字キーによる辞書変換は使える。学習した候補と漢字の選択を削除するには、韓国語サーバーが動いている状態で **Clear Korean history** の設定を開き、確認項目をオンにして確定する。

保存エラーと履歴削除の結果は Fcitx5 のデスクトップ通知に表示される。通知を受け取るには、Fcitx5 の Notifications アドオンとデスクトップの通知サービスを有効にする。設定を再読込できなければ現在の設定を保持し、起動時に読み込めなければシークレットモードで開始する。

Fcitx5 は設定を `${XDG_CONFIG_HOME:-$HOME/.config}/fcitx5/conf/mozc-ko.conf` に保存する。このファイルがない場合は、Mozc プロファイルの `korean-fcitx5.textproto` から対応する項目を読み込む。最初の適用で Fcitx5 の設定に移行する。Mozc プロファイルには `${XDG_CONFIG_HOME:-$HOME/.config}/mozc-ko` を使う。初回起動時に、以前の共有 Mozc プロファイル（`${XDG_CONFIG_HOME:-$HOME/.config}/mozc`、または既存の `$HOME/.mozc`）にある韓国語専用ファイル（`korean-fcitx5.textproto`、漢字履歴とその暗号鍵）だけを新しいプロファイルへコピーする。日本語 Mozc のファイルには触れない。別のプロファイルを使う場合は、その絶対パスを両プロセスの `MOZC_KO_PROFILE_DIR` に指定する。

INI には配列名が `Layout=신세벌식 P2` のように保存され、모아치기 を選ぶと `Order=Fill empty positions (모아치기)` が保存される。旧 textproto の `SHIN_SEBEOLSIK_P2`、`SHIN_SEBEOLSIK_2012`、`SEBEOLSIK_2014` と `engine_options { order: FILL }` も移行できる。

## フロントエンドごとの確認点

Fcitx5 の XKB キーコードから 8 を引いた evdev コードを `KeyboardEvent.code` に変換する。キーボード配列に左右されず、同じ物理位置が同じ韓国語キーになる。キーコードを送らないフロントエンドでは、ASCII キーシンボルから US 配列の位置を補う。AltGr が必要な配列では右 Alt による韓英切り替えを無効にできる。

確定済みテキストの漢字変換、数字・日付の書き換え、入力モード修復には、フロントエンドの周辺テキスト取得と削除機能が必要になる。アドオンは ICU で対象の両端が書記素境界かを調べ、Fcitx5 の削除単位である Unicode コードポイントに換算する。候補の選択には表示した世代と同じ本文・キャレット・選択が必要になる。文字の確定や数字入力で本文が変わる候補はクライアントの更新を待ち、学習も更新後の本文を確認できた場合に行う。サーバーが 15 ms のキー IPC 期限内に応答しなければ、確認済みの未確定文字を先に確定し、そのキーをアプリに渡す。応答確認用の IPC に返信が届くまで、後続のキーも待たずにアプリに渡す。候補が選べないときの Tab も、未確定文字を確定してからアプリに渡す。未確定文字だけの変換や補完は周辺テキストがなくても使える。パスワードや機密入力として通知された入力欄では候補と未確定を即時に取り下げ、直接入力にする。Fcitx5 が URL、メール、電話、数字用と通知した欄も直接入力にする。用途を通知しないフロントエンドでは通常の欄として扱う。

Fcitx5 のサーバー側 UI が同期更新中に対象の候補行を読み取った世代に限り、その候補を選択できる。クライアント側 UI は表示確認ができないため候補を出さない。表示ウィンドウの実際の描画と周辺テキストの通知精度については、利用する GTK、Qt、Wayland、X11 のアプリで確認する。Windows の設定画面、レジストリのユーザー定義連結語、JIS 用の誤字距離設定に対応する Linux UI と設定は今後の作業。

## アンインストール

1. 別の入力メソッドに切り替え、`fcitx5-configtool` で **Mozc Korean** を削除します。
2. この手順で起動した韓国語サーバーだけを停止します。端末で起動した場合は
   その端末で `Ctrl+C`、ユーザーサービスで起動した場合はそのサービスを停止して無効にします。
   デスクトップの自動起動に登録した場合はその登録も解除します。
3. この文書の手順でインストールしたファイルは次のコマンドで削除し、Fcitx5 を再起動します。
   配布パッケージを使った場合は同じパッケージマネージャーで削除します。

```sh
sudo make -C packaging/linux uninstall
```

設定や漢字履歴も
不要になった場合は、韓国語サーバーを止めた状態で使用中のプロファイルから
`korean-fcitx5.textproto`、`hanja-history.db`、`hanja-history.db.generation`、
保存に失敗したときに残ることがある `hanja-history.db.tmp` を削除します。同じプロファイルを他の Mozc 入力方式でも使用している場合は、
プロファイル全体を削除せず、上記のファイルを指定してください。
