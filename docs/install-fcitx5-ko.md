# Linux で Mozc Korean を Fcitx5 に追加する

Debian 13 と Fcitx5 5.1.12 を対象にした手順。入力メソッドの表示名は **Mozc Korean**、識別子は `mozc-ko`。Fcitx5 アドオンはユーザー権限で起動した `mozc_server --fcitx5_korean` に接続する。この起動モードは韓国語専用の IPC エンドポイントを開き、Windows TSF と同じ `KoreanSession` を入力コンテキストごとに使う。日本語 Mozc のエンドポイントと併用できる。

## ビルド

WSL では Linux 側のファイルシステム上のチェックアウトでビルドする。Bazelisk はリポジトリの設定で Bazel 9.0.2 を選ぶ。

```sh
sudo apt install build-essential clang pkgconf libfcitx5core-dev fcitx5-modules-dev libicu-dev python3 zip unzip
cd src
CC=clang bazelisk build -c opt //unix/fcitx5:fcitx5-mozc-ko.so //server:mozc_server
CC=clang bazelisk test -c opt //session:all
```

ヘッドレステストは Fcitx5 の testfrontend と描画を切り替えられるテスト用 UI を一時プロファイルで起動する。下記スクリプトでアドオンとサーバーのビルド、session とキー変換の Bazel テスト、ヘッドレス試験を実行する。Debian では `fcitx5 fcitx5-modules` を追加し、同じ `src/` から実行する。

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

実行ファイルは任意のパスから起動できる。IPC は同じユーザーとプロファイルに属する Linux の抽象 UNIX ソケットを利用する。アドオンとサーバーは同じユーザー、同じ Mozc プロファイルの環境で実行する。更新時は同じビルドのアドオンとサーバーを入れ、両方を再起動する。初回は Fcitx5 の設定で **Mozc Korean** を入力メソッドに追加する。

Fcitx fork のエンジンとファクトリに LGPL 表記があるため、このアドオンと Bazel 定義は BSD-3-Clause で新規実装した。Fcitx5 にはシステムの共有ライブラリとしてリンクする。組み込みの漢字と記号のテーブルは既存の BSD データを使う。 [比較対象の Fcitx5 ソース](https://github.com/fcitx/mozc/tree/a62e5979ba7ed185aec0d6bc8d3c3ea5c0f2eedb/src/unix/fcitx5)

## 入力と設定

- ハングルキーまたは右 Alt で韓英を切り替える。Dubeolsik では物理キー `r`、`k` で「가」を合成する。`Backspace` で直前の合成を戻し、`Space` で「가 」を確定する。
- 漢字キーまたは右 Ctrl で読みを変換する。Fcitx5 の候補一覧で矢印、`PageUp`、`PageDown`、数字、クリックが使える。`Enter` で確定し、`Esc` で候補を閉じる。「가」の変換を、未確定の状態と確定後の選択範囲の両方で確認できる。
- 韓国語の補完は `Tab` で採用できる。英数モードで誤って入力した `gksrmf` を直すときは、その語の末尾で `Ctrl+Shift+F12` を押し、候補の「한글」を選ぶ。

`fcitx5-configtool` の **アドオン → Mozc Korean → 設定** で変更できる。配列は 두벌식、세벌식 390、세벌식 최종 と 옛한글 用の 2 配列。字母順、単独字母の表示・確定形式、合成の各スイッチを調整できる。右 Alt と右 Ctrl の代替キーを個別に無効化しても、専用の 한/영 と 한자 キーは使える。誤打訂正と候補学習は既定でオフ。漢字の選択学習は独立した設定で、既定でオン。

適用すると、表示中の候補が閉じて新しい設定が次の打鍵に反映される。配列や合成の設定を変えると、現在の未確定文字は変更前の設定で確定する。無空白入力と分節編集（`no_space_mode`、`no_space_keys`、`no_space_toggle`）は Windows TSF 専用。Linux では通常の合成と Space 確定を使う。

履歴ポリシーの **Read existing Hanja history only** は既存の漢字順位を読み取り、学習と提案を停止する。**Disable suggestions and history** または **Incognito mode** では提案と漢字履歴を使わず、漢字キーによる辞書変換は使える。学習した候補と漢字の選択を削除するには、韓国語サーバーが動いている状態で **Clear Korean history** の設定を開き、確認項目をオンにして確定する。

保存エラーと履歴削除の結果は Fcitx5 のデスクトップ通知に表示される。通知を受け取るには、Fcitx5 の Notifications アドオンとデスクトップの通知サービスを有効にする。設定を再読込できなければ現在の設定を保持し、起動時に読み込めなければシークレットモードで開始する。

Fcitx5 は設定を `${XDG_CONFIG_HOME:-$HOME/.config}/fcitx5/conf/mozc-ko.conf` に保存する。このファイルがない場合は、Mozc プロファイルの `korean-fcitx5.textproto` から対応する項目を読み込む。最初の適用で Fcitx5 の設定に移行する。Mozc プロファイルには `${XDG_CONFIG_HOME:-$HOME/.config}/mozc`、または既存の `$HOME/.mozc` を使う。別のプロファイルを使う場合は、その絶対パスを両プロセスの `MOZC_KO_PROFILE_DIR` に指定する。

## フロントエンドごとの確認点

Fcitx5 の XKB キーコードから 8 を引いた evdev コードを `KeyboardEvent.code` に変換する。キーボード配列に左右されず、同じ物理位置が同じ韓国語キーになる。キーコードを送らないフロントエンドでは、ASCII キーシンボルから US 配列の位置を補う。AltGr が必要な配列では右 Alt による韓英切り替えを無効にできる。

確定済みテキストの漢字変換、数字・日付の書き換え、入力モード修復には、フロントエンドの周辺テキスト取得と削除機能が必要になる。アドオンは ICU で対象の両端が書記素境界かを調べ、Fcitx5 の削除単位である Unicode コードポイントに換算する。候補の選択には表示した世代と同じ本文・キャレット・選択が必要になる。文字の確定や数字入力で本文が変わる候補はクライアントの更新を待ち、学習も更新後の本文を確認できた場合に行う。サーバーが 5 ms の IPC 期限内に応答しなければ、そのキーをアプリに渡す。Space と Tab では、先に画面の未確定文字をそのまま確定する。候補が選べないときの Tab も、未確定文字を確定してからアプリに渡す。未確定文字だけの変換や補完は周辺テキストがなくても使える。パスワードや機密入力として通知された入力欄では候補と未確定を即時に取り下げ、直接入力にする。Fcitx5 が URL、メール、電話、数字用と通知した欄も直接入力にする。用途を通知しないフロントエンドでは通常の欄として扱う。

Fcitx5 のサーバー側 UI が同期更新中に対象の候補行を読み取った世代に限り、その候補を選択できる。クライアント側 UI は表示確認ができないため候補を出さない。表示ウィンドウの実際の描画と周辺テキストの通知精度については、利用する GTK、Qt、Wayland、X11 のアプリで確認する。ユーザー定義連結語と JIS 用の誤字距離設定は今後の作業。
