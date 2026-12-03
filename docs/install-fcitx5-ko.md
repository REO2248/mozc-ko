# Linux で Mozc Korean を Fcitx5 に追加する

Debian 13 と Fcitx5 5.1.12 を対象にした手順。入力メソッドの表示名は **Mozc Korean**、識別子は `mozc-ko`。Fcitx5 アドオンはユーザー権限で起動した `mozc_server --fcitx5_korean` に接続する。この起動モードは韓国語専用の IPC エンドポイントを開き、Windows TSF と同じ `KoreanSession` を入力コンテキストごとに使う。日本語 Mozc のエンドポイントと併用できる。

## ビルド

WSL では Linux 側のファイルシステム上のチェックアウトでビルドする。Bazelisk はリポジトリの設定で Bazel 9.0.2 を選ぶ。

```sh
sudo apt install build-essential clang pkgconf libfcitx5core-dev libicu-dev python3 zip unzip
cd src
CC=clang bazelisk build -c opt //unix/fcitx5:fcitx5-mozc-ko.so //server:mozc_server
CC=clang bazelisk test -c opt //session:all
```

ヘッドレステストは Fcitx5 の testfrontend と描画を切り替えられるテスト用 UI を一時プロファイルで起動する。下記スクリプトでアドオンとサーバーのビルド、session とキー変換の Bazel テスト、ヘッドレス試験を実行する。Debian では `fcitx5 fcitx5-modules fcitx5-modules-dev` を追加し、同じ `src/` から実行する。

```sh
bash unix/fcitx5/test_linux.sh --nocache_test_results
```

## インストール

実際に入力する Linux デスクトップに Fcitx5 と使用するアプリ用のフロントエンドをインストールする。Debian のシステムディレクトリを使う場合は、ビルド済みの `src/` から次を実行する。

```sh
fcitx_addons="$(pkg-config --variable=libdir Fcitx5Core)/fcitx5"
sudo install -Dm755 bazel-bin/unix/fcitx5/fcitx5-mozc-ko.so "$fcitx_addons/fcitx5-mozc-ko.so"
sudo install -Dm644 unix/fcitx5/mozc-ko-addon.conf /usr/share/fcitx5/addon/mozc-ko.conf
sudo install -Dm644 unix/fcitx5/mozc-ko.conf /usr/share/fcitx5/inputmethod/mozc-ko.conf
sudo install -Dm755 bazel-bin/server/mozc_server /usr/local/lib/mozc-ko/mozc_server
sudo install -Dm644 ../LICENSE /usr/local/share/doc/mozc-ko/LICENSE
sudo install -Dm644 data/libhangul/NOTICE /usr/local/share/doc/mozc-ko/libhangul-NOTICE
sudo install -Dm644 ko_predict/data/NOTICE /usr/local/share/doc/mozc-ko/ko-predict-NOTICE
sudo install -Dm644 ko_typo/LICENSE /usr/local/share/doc/mozc-ko/ko-typo-LICENSE
sudo install -Dm644 ko_rewriter/data/LICENSE.unicode /usr/local/share/doc/mozc-ko/LICENSE.unicode
sudo install -Dm644 ko_spacing/NOTICE /usr/local/share/doc/mozc-ko/ko-spacing-NOTICE
```

動作確認中は端末で次のコマンドを起動したままにする。常用する場合はデスクトップの自動起動に追加するか、systemd のユーザーサービスを作る。

```sh
/usr/local/lib/mozc-ko/mozc_server --fcitx5_korean
```

実行ファイルは任意のパスから起動できる。IPC は同じユーザーとプロファイルに属する Linux の抽象 UNIX ソケットを利用する。アドオンとサーバーは同じユーザー、同じ Mozc プロファイルの環境で実行する。Fcitx5 を再起動し、Fcitx5 の設定で **Mozc Korean** を入力メソッドに追加する。

Fcitx fork のエンジンとファクトリに LGPL 表記があるため、このアドオンと Bazel 定義は BSD-3-Clause で新規実装した。Fcitx5 にはシステムの共有ライブラリとしてリンクする。組み込みの漢字と記号のテーブルは既存の BSD データを使う。 [比較対象の Fcitx5 ソース](https://github.com/fcitx/mozc/tree/a62e5979ba7ed185aec0d6bc8d3c3ea5c0f2eedb/src/unix/fcitx5)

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

配列は `DUBEOLSIK`、`SEBEOLSIK_390`、`SEBEOLSIK_FINAL`、`SHIN_SEBEOLSIK_P2`、`SHIN_SEBEOLSIK_2012`、`SEBEOLSIK_2014`。모아치기 を使う場合は `engine_options { order: FILL }` を指定する。既定では初声・中声・終声の順に合成する。無空白入力と分節編集（`no_space_mode`、`no_space_keys`、`no_space_toggle`）は Windows TSF 専用。Linux では通常の合成と Space 確定を使う。漢字履歴の `hanja_learning` と候補学習の `learning` は独立している。候補学習のメモリ内履歴を消すには `clear_history_token` を別の文字列に変えるか、韓国語サーバーを再起動する。

## フロントエンドごとの確認点

Fcitx5 の XKB キーコードから 8 を引いた evdev コードを `KeyboardEvent.code` に変換する。キーボード配列に左右されず、同じ物理位置が同じ韓国語キーになる。キーコードを送らないフロントエンドでは、ASCII キーシンボルから US 配列の位置を補う。AltGr が必要な配列では `right_alt_toggles: false` を指定できる。

確定済みテキストの漢字変換、数字・日付の書き換え、入力モード修復には、フロントエンドの周辺テキスト取得と削除機能が必要になる。アドオンは ICU で対象の両端が書記素境界かを調べ、Fcitx5 の削除単位である Unicode コードポイントに換算する。候補の選択には表示した世代と同じ本文・キャレット・選択が必要になる。文字の確定や数字入力で本文が変わる候補はクライアントの更新を待ち、学習も更新後の本文を確認できた場合に行う。サーバーが 5 ms の IPC 期限内に応答しなければ、そのキーをアプリに渡す。Space と Tab では、先に画面の未確定文字をそのまま確定する。候補が選べないときの Tab も、未確定文字を確定してからアプリに渡す。未確定文字だけの変換や補完は周辺テキストがなくても使える。パスワードや機密入力として通知された入力欄では候補と未確定を即時に取り下げ、直接入力にする。Fcitx5 が URL、メール、電話、数字用と通知した欄も直接入力にする。用途を通知しないフロントエンドでは通常の欄として扱う。

Fcitx5 のサーバー側 UI が同期更新中に対象の候補行を読み取った世代に限り、その候補を選択できる。クライアント側 UI は表示確認ができないため候補を出さない。表示ウィンドウの実際の描画と周辺テキストの通知精度については、利用する GTK、Qt、Wayland、X11 のアプリで確認する。Windows の設定画面、レジストリのユーザー定義連結語、JIS 用の誤字距離設定に対応する Linux UI と設定は今後の作業。
