# ワーカーのビルドとテスト

作業ブランチを Gitea に push すると、Linux ネイティブと Windows
クロスビルドが `x64` ランナーのキューに入る。CI があるブランチでは、
通常のビルドとテストはワーカー端末で Bazel を起動せず、push した
コミットのジョブと成果物を使う。

## 使い方

PowerShell

```powershell
# 現在のブランチを push し、2 つのワークフローを待って成果物を保存する
pwsh -NoProfile -File tools/ko/ci_build.ps1 --push

# 実行の状態と URL だけを表示する
pwsh -NoProfile -File tools/ko/ci_build.ps1 --branch REO2248/gitea-ci --workflow xwin --status
```

Linux

```sh
bash tools/ko/ci_build.sh --push
bash tools/ko/ci_build.sh --branch REO2248/gitea-ci --workflow native --output ./ci-artifacts
```

| オプション | 動作 |
| --- | --- |
| `--push` | 現在のブランチを `origin` に push する。`master` へは push しない。push 後 45 秒たっても実行が見つからないワークフローは `workflow_dispatch` で開始する。 |
| `--dispatch` | その SHA に実行中のジョブがないワークフローを `workflow_dispatch` で開始する。 |
| `--status` | 実行の状態と URL を表示して終了する。 |
| `--rerun` | 完了した実行を同じ SHA で再実行し、ウォームキャッシュでの時間を測る。 |
| `--workflow both\|native\|xwin` | 対象のワークフローを選ぶ。既定は両方。 |
| `--input KEY=VALUE` | `workflow_dispatch` の入力。`--push` または `--dispatch` と組み合わせる。 |
| `--timeout MIN` | 待機時間 (分)。既定は 90 分。 |
| `--output DIR` | 成果物の保存先。既定は `.git/gitea-ci/<sha>/<run-id>-<attempt>/`。 |

CLI は `origin` のブランチ先端を照会し、その SHA のワークフローを待つ。
Git の既存の HTTPS 認証を使う。完了後は成果物を
`<artifact-id>-<name>.zip` として保存する。失敗した実行からもログを取得し、
終了コード 0 は全ワークフロー成功、1 は失敗・タイムアウト・認証エラーを表す。
実行の開始、完了、成果物は表示される `html_url` でも確認できる。作業中に
同じブランチを別のワーカーが更新した場合は、CLI が表示する SHA を確認する。

| ワークフロー | 成果物 |
| --- | --- |
| linux-native | `linux-native-test-logs` (Bazel と headless のログ)、`fcitx5-mozc-ko-deb` |
| linux-xwin | `linux-xwin-test-logs` (ビルド、Wine、MSI のログ)、`mozc-ko-windows-binaries`、`mozc-ko-msi` |

`.deb` と MSI は ZIP の中にあり、Windows のバイナリは
`mozc_tip32.dll`、`mozc_tip64.dll`、`mozc_server_win.exe` などを含む。
MSI は Linux 上で Qt と VC++ ランタイムを取得してクロスビルドし、
インストールされるファイル一覧を `windows-expected-files.txt` と比較する。
詳細は [Gitea CI の設定](../.gitea/ci/README.md) を参照。

## 所要時間

実測値。キュー待ちは含まず、ジョブの開始から完了まで。

| ワークフロー | コールド (キャッシュなし) | ウォーム (同じ SHA の再実行) |
| --- | --- | --- |
| linux-native | 25:02 (run 68782) | 3:11 |
| linux-xwin | 1:12:33 (run 68974) | 3:51 |

コールドの内訳は、ネイティブが依存パッケージの導入 1:29、Bazel の
ビルドとテスト 23:18、`.deb` 作成と headless テスト 0:15。Windows は
依存パッケージの導入 2:59、xwin splat 0:44、Qt と ICU の導入 1:25、
クロスビルド 52:14、Wine テストのビルドと実行 13:46、MSI の作成と
比較 0:21。ウォームではどちらも数分で、その大半は依存パッケージの
導入とキャッシュの展開。マシンの負荷によりコールドの時間は変動する。

ランナーは複数のジョブを並行して実行するが、他のワーカーのビルドが
混むと `queued` のまま数十分から数時間待つことがある。`--status` で
状態とジョブの URL を確認し、待つ間はローカルの Bazel を起動しない。

## 本番予算のヘッドレス試験

通常の push では headless テストを 1 回、緩和した時間予算で実行する。
ランナー上で本番の応答予算を繰り返し測るには、`workflow_dispatch` の
`headless_repeat` を 2 以上にして実行する。2 回以上のときは
`MOZC_KO_TEST_RELAXED_TIMING=0` で同じテストを繰り返し、失敗した回数を
`headless production-timing runs: N, failures: M` としてログと
ジョブサマリーに残す。

```powershell
pwsh -NoProfile -File tools/ko/ci_build.ps1 --workflow native --dispatch `
  --input headless_repeat=30 --timeout 60
```

時間切れで止まった回は failure として数える。失敗した実行のログは
`linux-native-test-logs` の `headless.log` にまとまる。2026-12-04 に
ネイティブランナーで 30 回実行したときは、途中停止は 0 回だった
(run 68745、7:45)。

## キャッシュと再実行

Linux と Windows の Bazel ディスクキャッシュとリポジトリキャッシュを
個別に保存する。キーは Bazel の設定ファイル、`install-bazel.sh`、
xwin のバージョンとハッシュ、導入したパッケージの digest と SHA で、
同じ digest の後続コミットは `restore-keys` で前回のキャッシュを復元する。
ワークフローだけを編集した場合は digest が変わらないため、CI の手順を
直してもキャッシュはそのまま使える。Bazel は入力の変わったアクション
だけを再実行する。Windows SDK、CRT、ATL の xwin splat は別のキャッシュ
で復元し、lld-link 用の大文字小文字の別名もそこに保存する。ディスク
キャッシュは 4 GiB、リポジトリキャッシュは 2 GiB に切り詰めてから保存する。

初回の実行時間と、同じ SHA を `--rerun` で再実行した時間を比較する。
キャッシュヒットは `actions/cache` のログ、保存前後のサイズは
ジョブサマリーに出る。

```powershell
pwsh -NoProfile -File tools/ko/ci_build.ps1 --workflow xwin --rerun
```

## Windows 実機が必要な作業

CI は xwin の x64/x86 ツールチェーンで TIP DLL、変換サーバー、
renderer、broker、cache service、カスタムアクションまでをコンパイルし、
MSI を参照 MSI と比較する。次の項目は Windows 実機でしか確認できない。

| 項目 | 理由 |
| --- | --- |
| TSF の実入力、IME 切替、再変換 | Wine の TSF 実装では代替できない。32 ビットと 64 ビットの両方で確認する |
| 変換サーバーの描画、サービスと権限 | 対話セッションとサービスの権限が Wine と異なる |
| インストール、更新、ロールバック、アンインストール | MSI のカスタムアクションを実際に実行する必要がある |
| ICE 検証 | WiX の ICE は Windows の MSI API を要求する |
| Qt 設定画面 | ツールは CI でクロスビルドするが、画面の操作と表示は実機で確認する |

Windows の単体テストは Wine で実行する。ジョブは `/run/user/0` を作成し、
`wineboot -u` で `WINEPREFIX` を先に初期化してから、Bazel のサンドボックスを
使わずに (`--strategy=TestRunner=standalone`) 実行する。`/run/user/0` が無いと
Wine は `$TMPDIR` に退避して `free(): invalid pointer` で中断し、サンドボックス内
では `/run` が読み取り専用になるため。`//win32/tip:korean_tsf_test` は Wine に
無い TSF/UIA を、`//win32/tip:tip_hanja_range_test` は Windows のシステム ICU
(`icuuc.dll`) を必要とするため対象外とし、残りの 10 ターゲット 170 ケースは
Wine で通る。

MSI は参照 MSI なしで作成する。Qt と VC++ ランタイムは
`.gitea/ci/qt-inputs.json` のバージョンと SHA-256 で固定し、
`windows-inputs.json` の `windows_x64_msi` が null のときは
`windows-expected-files.txt` とファイル一覧を比較する。参照 MSI を
ピンした場合は、その登録テーブルとファイル一覧との比較に切り替わる。
