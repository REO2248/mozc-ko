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

## 2026-12-04 追試（キャッシュ常駐化と 3 本同時）

### 運用の変更

- `bazel-remote` を WMI 経由で起動するようにし、呼び出し元のシェルを閉じても
  停止しないことを確認した（2:16 起動のプロセスが 4:31 時点でも同一 PID で稼働）。
  `with-slot.ps1` はキャッシュが応答しなければ `setup_bazel_cache.ps1` を呼び直す。
- スロットの起動条件を、空き RAM **8 GiB**、ビルドに使う各ドライブの空き
  **30 GiB + 稼働枠 × 12 GiB** に変更した。枠は既定 3 本、`MOZC_BAZEL_MAX_SLOTS`
  で 1〜4 本。稼働中のビルドを除いた空き RAM が 8 GiB を超えていれば次の 1 本を許可する。
  コールドの `//:package` が一時的に 15 GiB 前後まで増えるため、空き 50 GiB の C: では
  2 本まで、54 GiB 以上あるドライブで 3 本目を許可する。
- `setup_worktree.ps1` は選択したキャッシュの場所と 11 / 12 GiB の上限を表示する。

### コールドの `//:package` + 韓国語テスト

`f0349ab85` の worktree `w1`、空の output base、`--jobs=4`、
`build //:package //hangul:all //hanja:dictionary_test //ko_predict:predictor_test
--config=release_build` を実行した。

| 観測 | 結果 |
| --- | ---: |
| Bazel の経過時間 | **2,768.539 秒**（Critical Path 293.83 秒） |
| アクション数 | 6,300（remote cache hit 1,017、internal 2,548、local 2,735） |
| 実行を開始するまでのスロット待ちを含む壁時計 | **3,207 秒**（待ち約 439 秒） |
| 終了時の output base | **1.06 GiB** |
| 生成した MSI | **30,232,576 bytes**（`win32/installer/mozc-ko.msi`） |
| 共有 CAS（前 → 後） | 1.86 → **2.14 GiB**（非圧縮 3.35 GiB、54,039 ファイル） |

Critical Path が 293.83 秒なのに経過時間が 2,768 秒なので、このコールドビルドは
`--jobs=4` と Windows の runfiles ツリー作成で直列化されている。3 本を同時に
流す場合は 1 本あたりのジョブ数を増やすより、まずキャッシュヒットで短縮する方が効く。
1 本だけをコールドで回すときは `--jobs` を 8〜12 に上げる余地がある
（3 本同時なら 4 × 3 = 12 プロセスで 20 論理コアを使い切る）。

### 3 本同時の計測

同じコミット `f0349ab85` の 3 worktree（`w1`〜`w3`）、空の output base、
テスト 7 本ずつ（`//hangul:all //hanja:dictionary_test //ko_predict:predictor_test`、
`--build_tests_only --nocache_test_results --config=release_build`）。

| 観測 | 結果 |
| --- | ---: |
| 3 クライアントの Bazel 経過時間 | **270.951 / 293.583 / 310.169 秒** |
| チケット投入から終了までの壁時計 | 803.6 / 1,100 / 1,373 秒（スロット待ちでずれる） |
| テスト | 各 7/7 通過 |
| 終了時の output base | **0.25 GiB × 3 = 0.75 GiB** |
| リモートヒット | 0（このコミットの出力がまだキャッシュになく、3 本が同じアクションを重複実行した） |
| 3 本稼働中のプロセス群ピーク（22:33 の計測） | **4.640 GiB** |
| ホストの空き RAM 最小（同上） | **8.919 GiB** |

output base の論理サイズを再走査したところ、以前の 8.16 GB という値は
`execroot` 内のジャンクションを二重に数えたものだった。reparse point を除いた
定常サイズは上表の 0.25 GiB で、外部リポジトリは
`C:/bz/mk/repository/contents` へのジャンクションなので worktree ごとに複製されない。
3 本の同時実行時も、共有 CAS と repository cache を含めた実使用は数 GiB に収まる。

### 導入前後の比較

| 指標 | 導入前 | 導入後 |
| --- | ---: | ---: |
| 3 worktree の output base 合計 | 2.31 GiB（既存 3 base） | 1.27 GiB（同時稼働時）/ 0.75 GiB（3 本のテスト定常） |
| worktree 間の重複 | 155.37 MiB | 外部リポジトリはジャンクション、CAS は 1 箇所 |
| 1 本あたりのコールドビルド | 1,100.202 秒（テスト 7 本） | 2,768.539 秒（package + テスト、6,300 actions、対象が異なる） |
| 3 本同時投入時のビルド時間 | 直列化（1 枠） | 271〜310 秒/本（Bazel elapsed、壁時計はスロット待ち込み 804〜1,373 秒） |
| 3 本同時の RAM | 空き 1 GiB 未満まで低下（問題発生時） | ピーク 4.640 GiB、空き最小 8.919 GiB |
| ディスク | D: 残 2.10 GiB → 0 bytes | 空き 30 GiB 未満で新規ビルドを待機（稼働枠ごとに +12 GiB） |
| 共有キャッシュ | なし | 11 GiB で削除、12 GiB で書込拒否 |

導入後も、他のワーカーが 3 枠を使い切っている間は新しいビルドが待つ。
2026-12-04 04:30 以降、C: の空きが 20 GiB を下回ったため追加の 3 本計測は
スロット待ちのまま中止し、上記の同時投入済みの計測を採用した。これは容量を守る
ための意図した動作で、以前のように D: が 0 bytes になってビルドが途中で落ちる
ことはない。空きが戻れば同じスロットで再開する。

04:30〜04:57 には、他のワーカーの 3 本が出力中の一時的なピークで C: の空きが
24 GiB から 3.9 GiB まで下がった（Docker 34 GiB と WSL 22 GiB が常時占有している）。
この間、新規ビルドは 20 GiB の床で待機したが、稼働中のビルドは止めないため床を
大きく割った。そこで床を **30 GiB + 稼働枠 × 12 GiB** に上げ、C: のように空きが
50 GiB のドライブではコールドの `//:package` を 2 本までに制限する。
キャッシュ (11/12 GiB) と output base を同じドライブに置いているので、
圧迫が続く場合は `%LOCALAPPDATA%\mozc-ko\cache-v2.location` を削除して空きの多い
ドライブでセットアップし直すか、上限を 8/10 GiB に下げる。空きが戻れば待機中の
ビルドは再開する。
