# ワーカーのビルドとテスト

作業ブランチを Gitea に push すると、Linux ネイティブと Windows
クロスビルドが `x64` ランナーのキューに入る。CI があるブランチでは、
通常のビルドとテストはワーカー端末で Bazel を起動せず、push した
コミットのジョブと成果物を使う。

PowerShell

```powershell
pwsh -File tools/ko/ci_build.ps1
pwsh -File tools/ko/ci_build.ps1 --branch REO2248/gitea-ci --workflow xwin --status
```

Linux

```sh
bash tools/ko/ci_build.sh
bash tools/ko/ci_build.sh --branch REO2248/gitea-ci --workflow native --output ./ci-artifacts
```

CLI は `origin` のブランチ先端を照会し、その SHA のワークフローを待つ。
Git の既存の HTTPS 認証を使う。既定の待機時間は 90 分で、`--timeout`
で分単位に変更できる。完了後は ZIP を Git の `gitea-ci` ディレクトリ
または `--output` の指定先に保存する。失敗した実行からも利用できる
ログを取得し、終了コードで失敗を返す。実行の開始、完了、成果物は
各ジョブのリンクでも確認できる。作業中に同じブランチを別のワーカーが
更新した場合は、CLI が表示する SHA を確認する。

| 対象 | CI の経路 | 実機で確認する項目 |
| --- | --- | --- |
| Fcitx5 アドオン、サーバー、韓国語テスト、`.deb` | Linux でビルドし、展開したパッケージで headless テストを実行 | 対象バージョンの実デスクトップでのフロントエンド連携 |
| Windows x64/x86 TIP DLL | xwin の x64/x86 ツールチェーンでコンパイル、リンク | 32 ビットと 64 ビットアプリの TSF 実入力、IME 切替、再変換 |
| Windows 変換サーバー、renderer、broker、cache service、MSI カスタムアクション | x64 クロスビルド | 描画、サービスと権限、インストール中のカスタムアクション実行 |
| Windows 韓国語単体テスト | Hangul、Hanja、session、TIP を Wine で試行。失敗はログとサマリーで確認 | Wine で利用できない TSF や Win32 の挙動 |
| Qt 設定画面 | Windows 参照 MSI に含まれる `mozc_tool.exe` と Qt ランタイムを再利用 | Qt ツールの変更時に Windows で再ビルドし、設定画面を操作 |
| Windows MSI | 参照 MSI のピンがある場合、WiX を Wine で起動して同一 WXS から作成し、登録テーブルとファイル一覧を比較 | ICE 検証、インストール、更新、ロールバック、アンインストール |

表はワークフローの実装範囲を示す。実行結果は Actions のジョブで確認する。
参照 MSI の登録方法は [Gitea CI の設定](../.gitea/ci/README.md) を参照。

## キャッシュと再実行

Linux と Windows の Bazel ディスクキャッシュとリポジトリキャッシュを
個別に保存する。同じビルド設定の後続コミットでは前回のキャッシュを
復元し、Bazel が入力の変わったアクションを再実行する。Windows SDK、
CRT、ATL の xwin splat は別のキャッシュで復元する。

初回の実行時間と、同じ SHA を `--rerun` で再実行した時間を比較する。
実行時間は CLI と Gitea Actions で確認でき、キャッシュヒットは
`actions/cache` のログ、保存前後のサイズはジョブサマリーに出る。

```powershell
pwsh -File tools/ko/ci_build.ps1 --workflow xwin --rerun
```

ジョブが `queued` のままの場合は、Actions のジョブが要求する
`x64` と利用可能な Linux ランナーのラベルを確認する。
