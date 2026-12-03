# Linux で Mozc Korean を Fcitx5 に追加する

Debian 13 と Fcitx5 5.1.12 を対象にした手順。入力メソッドの表示名は **Mozc Korean**、識別子は `mozc-ko`。Fcitx5 アドオンはユーザー権限で起動した `mozc-ko-server` に接続する。サーバーは韓国語専用の IPC エンドポイントを開き、Windows TSF と同じ `KoreanSession` を入力コンテキストごとに使う。日本語 Mozc のエンドポイントと併用できる。

## ビルドと直接インストール

WSL では Linux 側のファイルシステム上のチェックアウトでビルドする。Bazelisk はリポジトリの設定で Bazel 9.0.2 を選ぶ。以下のコマンドはリポジトリのルートから実行する。

```sh
sudo apt install build-essential clang pkgconf libfcitx5core-dev libicu-dev python3 zip unzip fcitx5 hicolor-icon-theme
make -C packaging/linux build
sudo make -C packaging/linux install
```

`make install` はビルド済みのファイルをインストールする。`DESTDIR` を使うと他のディレクトリにインストールできる。Fcitx5 のアドオンとデータのパスは `Fcitx5Core.pc` の `libdir` と `prefix` から取得する。システムの Fcitx5 と、使用するアプリ用のフロントエンドをインストールしておく。 [Fcitx5 のアドオン配置](https://fcitx-im.org/wiki/Develop_an_simple_input_method)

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

セッションの通常ユーザーとして `mozc-ko-server` を起動したままにする。常用する場合はデスクトップの自動起動に `mozc-ko-server` を追加できる。サーバーとアドオンは同じユーザーと Mozc プロファイルの環境で実行する。Fcitx5 を再起動し、設定で **Mozc Korean** を入力メソッドに追加する。 [Fcitx5 の入力メソッド追加手順](https://fcitx-im.org/wiki/Input_method_engines)

ヘッドレス試験は一時プロファイルで Fcitx5 の testfrontend とテスト用 UI を起動し、物理キーイベント、候補 UI、IPC、commit を検証する。2벌식の `r`、`k` で合成した「가」は最初の Enter で確定し、次の Enter はアプリに届く。漢字変換を明示的に開始すると、Enter は画面の候補を確定する。Debian では `fcitx5 fcitx5-modules fcitx5-modules-dev` を入れて実行する。 [Fcitx5 testfrontend](https://github.com/fcitx/fcitx5/blob/5.1.12/testing/testfrontend/testfrontend.cpp)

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

## 入力と設定

- ハングルキーまたは右 Alt で韓英を切り替える。Dubeolsik では物理キー `r`、`k` で「가」を合成する。`Backspace` で直前の合成を戻し、`Space` で「가 」を確定する。
- 漢字キーまたは右 Ctrl で読みを変換する。Fcitx5 の候補一覧で矢印、`PageUp`、`PageDown`、数字、クリックが使える。`Enter` で確定し、`Esc` で候補を閉じる。「가」の変換を、未確定の状態と確定後の選択範囲の両方で確認できる。
- 韓国語の補完は `Tab` で採用できる。英数モードで誤って入力した `gksrmf` を直すときは、その語の末尾で `Ctrl+Shift+F12` を押し、候補の「한글」を選ぶ。

設定ファイルは `${XDG_CONFIG_HOME:-$HOME/.config}/mozc/korean-fcitx5.textproto`。既存の `$HOME/.mozc` ディレクトリがある場合はそちらを使う。別のプロファイルを使う場合は、プロファイル用ディレクトリの絶対パスを両プロセスの `MOZC_KO_PROFILE_DIR` に指定する。形式は [`KoreanConfig`](../src/protocol/config.proto) の protobuf テキスト形式。サンプルの値に変えたい項目だけ記載し、保存後に別の入力メソッドへ切り替えてから **Mozc Korean** に戻す。

```textproto
layout: SEBEOLSIK_390
right_alt_toggles: false
right_ctrl_converts: true
engine_options {
  tense_by_double_stroke: true
}
completion: true
next_word: true
typo: false
number: true
date: true
emoji: true
repair: true
spacing: true
learning: false
hanja_learning: true
```

配列は `DUBEOLSIK`、`SEBEOLSIK_390`、`SEBEOLSIK_FINAL`。設定を省略するとプロトコルの既定値を使う。無空白入力と分節編集（`no_space_mode`、`no_space_keys`、`no_space_toggle`）は Windows TSF 専用。Linux では通常の合成と Space 確定を使う。漢字履歴の `hanja_learning` と候補学習の `learning` は独立している。候補学習のメモリ内履歴を消すには `clear_history_token` を別の文字列に変えるか、韓国語サーバーを再起動する。

## フロントエンドごとの確認点

Fcitx5 の XKB キーコードから 8 を引いた evdev コードを `KeyboardEvent.code` に変換する。キーボード配列に左右されず、同じ物理位置が同じ韓国語キーになる。キーコードを送らないフロントエンドでは、ASCII キーシンボルから US 配列の位置を補う。AltGr が必要な配列では `right_alt_toggles: false` を指定できる。

確定済みテキストの漢字変換、数字・日付の書き換え、入力モード修復には、フロントエンドの周辺テキスト取得と削除機能が必要になる。アドオンは ICU で対象の両端が書記素境界かを調べ、Fcitx5 の削除単位である Unicode コードポイントに換算する。候補の選択には表示した世代と同じ本文・キャレット・選択が必要になる。文字の確定や数字入力で本文が変わる候補はクライアントの更新を待ち、学習も更新後の本文を確認できた場合に行う。サーバーが 5 ms の IPC 期限内に応答しなければ、そのキーをアプリに渡す。Space と Tab では、先に画面の未確定文字をそのまま確定する。候補が選べないときの Tab も、未確定文字を確定してからアプリに渡す。未確定文字だけの変換や補完は周辺テキストがなくても使える。パスワードや機密入力として通知された入力欄では候補と未確定を即時に取り下げ、直接入力にする。Fcitx5 が URL、メール、電話、数字用と通知した欄も直接入力にする。用途を通知しないフロントエンドでは通常の欄として扱う。

Fcitx5 のサーバー側 UI が同期更新中に対象の候補行を読み取った世代に限り、その候補を選択できる。クライアント側 UI は表示確認ができないため候補を出さない。表示ウィンドウの実際の描画と周辺テキストの通知精度については、利用する GTK、Qt、Wayland、X11 のアプリで確認する。Windows の設定画面、レジストリのユーザー定義連結語、JIS 用の誤字距離設定に対応する Linux UI と設定は今後の作業。
