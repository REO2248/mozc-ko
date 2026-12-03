# Windows Bazel キャッシュの計測

2026-12-03 に Windows 開発機で計測した。対照用 worktree は `f0349ab85`、
Bazel は 9.0.2。サイズ表示は GiB（1 GiB = 1,073,741,824 bytes）。

## 導入前

| 観測 | 結果 |
| --- | ---: |
| 最初に確認した C: / D: の空き | 56.76 / 2.10 GiB |
| マシンの物理 RAM / 最初の空き | 63.62 / 19.02 GiB |
| `D:/bz/shared-disk` | 2.735 GiB、52,665 ファイル |
| `D:/bz/shared-repository` | 0.519 GiB、31,806 ファイル |
| 既存の `integ-vm3`、`hanja-context`、`rev-shin` の output base 合計 | 2,478,474,896 bytes（2.308 GiB） |
| 上記 3 base で重複したファイルの余分な分 | 1,942 ファイル、155.37 MiB |

重複は 3 base に残った通常ファイルのうち、同じ相対パス・長さ・SHA-256 を持ち、
ファイル ID が異なるものの 2 個目以降を数えた。ジャンクションとシンボリックリンクは
走査せず、パスの異なる同一データは集計から外した。各 base には中断や掃除の影響が
残っている。サイズは論理ファイル長で、NTFS の割当量とは異なる。

既存の韓国語テストログ `D:/bz/hanja-context-build.log` は **106.138 秒**で、
1,003 disk cache hit と 29 local（spawn の外部キャッシュヒット率 **97.19%**）。
再実行ログ `D:/bz/hanja-context-build2.log` は **43.997 秒**で、local action cache から
1,715 件を再利用し、disk cache hit は 9 件、local は 23 件（同 **28.13%**）。
両ログの対象は異なるため、同一ターゲットの速度比較には使わない。既存の
`integ-vm3-evidence/package-resume.log` の 2,650.896 秒は、失われたキャッシュ入力で
失敗した再開ビルドの時間である。

同じソースの対照計測では、共有アクションキャッシュを無効にし、空の output base で
`//hangul:all //hanja:dictionary_test //ko_predict:predictor_test` を
`--config=release_build --build_tests_only --jobs=4` で実行した。
**7/7 テストが通過**し、Bazel の経過時間は **1,100.202 秒**、完了時の output base は
**0.255 GiB**、サンプリングしたビルドの最大ワーキングセットは **1.683 GiB** だった。
対照計測の最中にも別の worktree のビルドが稼働していた。

## 導入設定

初回セットアップは C: の空きが多かったため、`C:/bz/mk` を選んだ。bazel-remote の
公開バイナリの SHA-256 は `6a6b64666c2238ec6b49b7b29f5e41e4149de09417a0028897c9bffe40376876`。
起動ログで削除開始 11 GiB と書き込み拒否 12 GiB を確認した。Windows の Bazel は
`127.0.0.1:17691` の HTTP キャッシュを参照している。

Bazel 9.0.2 は外部リポジトリの runfiles を `.runfiles/<repo>/` に 1 回だけ配置する。
Windows のテストに必要な通常の runfiles は維持した。
[Bazel 9.0.2 の Runfiles 実装](https://github.com/bazelbuild/bazel/blob/9.0.2/src/main/java/com/google/devtools/build/lib/analysis/Runfiles.java#L337-L350)

スロット単体の確認では、空き RAM 15.7 GiB の時点で、先行 2 本に続く 3 本目は
16 GiB の基準を満たすまで待った。D: 向けのプロセスが容量不足で待機中にも、
C: 向けのプロセスは実行できた。Windows ドライブのコロンを含む引数と終了コードの
受け渡しも確認した。

## 導入後の 3 worktree

`shin`、`a11y`、`perf` の Bazel クライアントは 22:33:43〜23:01:13 JST の
約 **27 分 30 秒**にわたり同時に稼働した。いずれも C: の共有キャッシュを使った。
既存 worktree の対象とキャッシュの初期状態は異なる。

| worktree | 3 本稼働中の output base | 同時稼働中のプロセス群の最大ワーキングセット |
| --- | ---: | ---: |
| `shin` | 0.426 GiB | 1.891 GiB |
| `a11y` | 0.462 GiB | 1.932 GiB |
| `perf` | 0.381 GiB | 1.664 GiB |
| 合計 | 1.269 GiB | 同時サンプルで最大 4.640 GiB |

ディスクは 22:59 JST 頃に走査し、RAM は約 6.5 秒間隔で Bazel クライアント・JVM と
その子プロセスのワーキングセットを集計した。各行のピークが観測された時刻は異なる。
23:01 JST までに観測したホストの空き RAM の最低値は **8.919 GiB**。共有 CAS は
22:59 JST に約 **0.635 GiB**、共有リポジトリと Bazel インストールの観測値は
約 **0.795 GiB** と **0.170 GiB**。共有分を含む論理サイズの参考合計は約 **2.87 GiB**。
WSL や他アプリのメモリはプロセス群の値から外れ、ホストの空き RAM には反映される。

`a11y` の `//win32/tip:korean_tsf_test` は指定された 2 ケースが通過した。
ビルド時間は **1,689.777 秒**、完了時の output base は **0.483 GiB**。
35 remote cache hit と 988 local で、外部キャッシュヒット率は **3.42%**。
`shin` は Hangul、韓国語セッション、TSF の **7/7 ターゲットが通過**し、
所要時間は **1,751.731 秒**、完了時の output base は **0.472 GiB**。
47 remote cache hit と 1,005 local で、外部キャッシュヒット率は **4.47%**。

`perf` のクライアントは開始から約 **3,093 秒**後に終了し、その時点の output base は
**1.565 GiB**。D: の空きが 0 bytes まで下がった時刻にログが途中で途切れているため、
終了コードと結果は確認できなかった。3 worktree の終了時 output base の合計は
**2.520 GiB**、最後の終了時点で共有 CAS は **1.315 GiB** だった。
