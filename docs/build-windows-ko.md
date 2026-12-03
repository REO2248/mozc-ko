# mozc-ko Windows ビルド手順

同じ Windows 開発機で複数の worktree を使う場合、Qt、LLVM、MSYS2、Ninja と
Bazel のキャッシュを同じ Windows ユーザー内で共有できる。
上流の手順は [build_mozc_in_windows.md](build_mozc_in_windows.md) を参照。
成果物は `src/bazel-bin/win32/installer/mozc-ko.msi`。
インストールと実機確認は [Windows 版のインストール](install-ko.md) を参照。

## 前提と動作確認環境

| 項目 | バージョン |
|---|---|
| OS | Windows 11 Pro 10.0.26300 (x64, 20 論理コア) |
| Visual Studio | 2022 Community 17.14 (MSVC 14.44.35207) |
| Windows SDK | 10.0.26100.0 |
| Python | 3.14.0 (`C:\Python314`) |
| .NET SDK | 9.0.321 |
| Bazelisk / Bazel | 1.29.0 / 9.0.2 (`src/.bazeliskrc` で固定) |
| CMake | 4.0.3 |
| PowerShell | 7 以降 |
| WSL | x64 または ARM64 の Linux ディストリビューションと Windows からの localhost 転送 |
| `update_deps.py` が取得 | LLVM (clang-cl) 23.1.6, MSYS2, Ninja 1.11.0, Qt 6.9.1 |

Visual Studio Installer の「C++ によるデスクトップ開発」に加え、
MSVC と同じバージョンの **C++ ATL for latest v143 build tools (x86 & x64)**
(`Microsoft.VisualStudio.Component.VC.ATL`) を個別コンポーネントで有効にする。
セットアップは選択中の MSVC の `atlmfc/include/atlbase.h` を確認する。
Visual Studio Build Tools 2022 を使う場合も同じ ATL コンポーネントが必要。
既定の x64 パッケージでは ARM64 向けの VS コンポーネントは不要。
[Visual Studio Community のコンポーネント一覧](https://learn.microsoft.com/visualstudio/install/workload-component-id-vs-community?view=vs-2022)

ATL 導入前に Bazel を実行していた場合は、導入後の最初のビルドで新しい
output base を使う。既存の `local_config_cc` には ATL 導入前の `INCLUDE` と
`LIB` が残り、`atlbase.h` が見つからないことがある。セットアップを再実行し、
`src` から D: 上の未使用のパスを指定してビルドする。

```powershell
& D:/bz/with-slot.ps1 bazelisk "--bazelrc=$env:LOCALAPPDATA\mozc-ko\remote.bazelrc" "--output_base=$env:MOZC_BAZEL_STORAGE/after-atl" build //:package --config release_build
```

## 共有依存関係の初期化

各依存バージョンの初回だけ、リポジトリのルートで Qt のライセンス条件を確認してから実行する。

```powershell
.\tools\ko\setup_worktree.ps1 -AcceptQtLicense
```

同じ依存スクリプトで構築済みの x64 リリース版がある場合は、一度だけ共有領域に取り込める。
Anaconda を PATH から外して構築した、動作確認済みの依存関係を使う。

```powershell
.\tools\ko\setup_worktree.ps1 -SeedWorktree 'D:\path\to\built-worktree'
```

依存関係の保存先は `%LOCALAPPDATA%\mozc-ko\deps\<arch>-<hash>`。
ハッシュは依存セットアップ用スクリプトから計算する。初期化はファイルロックで直列化される。

## 新しい worktree をセットアップしてビルド

PowerShell 7 で worktree のルートから実行する。既に旧制御スクリプトを使っている開発機では、
初回のみ `-InstallSlotWrapper` を付けて `D:/bz/with-slot.ps1` を更新する。WSL の既定ディストリビューションを
使う。明示的に選ぶ場合は `-CacheDistro Debian` のように指定する。

```powershell
.\tools\ko\setup_worktree.ps1
Set-Location src
& D:/bz/with-slot.ps1 bazelisk "--bazelrc=$env:LOCALAPPDATA\mozc-ko\remote.bazelrc" "--output_user_root=D:/bz/mk/out" build //:package --config release_build
```

MSI のビルドとテストの一覧は [開発者ガイド](mozc-ko-development.md#windows-msi) も参照。
Bazel の出力とキャッシュは `D:/bz/mk` に置き、JVM を `-Xmx3g`、並列ジョブを 4 に制限する。
作業が終わったら同じ設定で `bazelisk shutdown` を実行する。

セットアップは `src/third_party` に共有依存関係へのジャンクションを作成し、そのシェルの
PATH から Anaconda を外す。`BAZEL_VC` が未設定なら、ATL が入った Visual Studio を検出する。
新しいビルド用シェルでも同じ環境を設定するには、セットアップを再実行する。
共有依存関係が揃った状態では、第 2 worktree のセットアップに約 2.5 秒かかった。
既に個別に展開した依存ディレクトリがある場合は、退避してから実行する。
共有先を更新する場合はセットアップスクリプトで新しいバージョンを初期化する。
ジャンクションを作成した worktree で `update_deps.py` や `build_qt.py` を直接実行すると、
共有依存関係に影響する。

セットアップは [bazel-remote v2.6.4](https://github.com/buchgr/bazel-remote/releases/tag/v2.6.4)
（Apache-2.0）の公開バイナリを SHA-256 で照合し、WSL 上で起動する。プロセスは呼び出し元の
シェルから切り離すため、シェルを閉じても停止しない。Windows 上の Bazel は
`http://127.0.0.1:17691` を使う。WSL やキャッシュが停止していれば、`with-slot.ps1` が
`setup_bazel_cache.ps1` を呼び直して再起動する。手動で確認する場合も同じスクリプトを実行する。
`remote.bazelrc` は worktree ごとに独立した output base を共有 output user root の下に割り当てる。
`--remote_download_toplevel` により、キャッシュヒット時に MSI やテストの成果物とローカル実行に
必要な入力を取得する。テスト用の Windows runfiles は有効のまま使う。1 ビルドあたり `--jobs=4`、
Bazel サーバーのヒープ上限は 3 GiB、ローカルアクションのスケジューリング上のメモリは 4096 MiB。

同時実行は既定で最大 3 本（`MOZC_BAZEL_MAX_SLOTS` で 1〜4 に変更できる）。新規実行時、
起動枠を 1 本追加するために、空き RAM が 8 GiB、output root とキャッシュの各ドライブの
空きが 20 GiB 必要になる。加えて使用中の枠 1 本ごとにディスク 4 GiB を足す
（例: 2 本稼働中なら 28 GiB）。`--remote_download_toplevel` の定常 output base は
1〜2 GiB なので、空き 50 GiB のドライブでも 3 本を許可する。空き RAM は稼働中の
ビルドを除いた値なので、次の 1 本は空きが 8 GiB を超えていれば開始できる。
bazel-remote が停止していればラッパーが `tools/ko/setup_bazel_cache.ps1` を呼び直す。
古いスロットスクリプトを読み込んだプロセスは従来の 1 枠を使用する。
スロット更新後の設定を使うには、新版でコマンドを起動し直す。
別のラッパースクリプトで Bazel を起動する場合は、設定済みシェルの
`MOZC_BAZEL_STORAGE` を引き継ぎ、そのドライブに出力とキャッシュを置く。
ログをファイルに保存する場合も、空き容量のあるドライブを使う。
[Bazel の出力ディレクトリ](https://bazel.build/remote/output-directories)

## ディスク使用量と掃除

- worktree ごとにソース約 170 MiB と Bazel の output base の容量が必要。
  Phase 0 の output base (`%USERPROFILE%\_bazel_<user>\<hash>`) は約 1.9 GB。
- 共有領域に取り込んだビルド済み依存関係は約 1.44 GiB。
  ソースから初回構築する場合は Qt ソースやダウンロードアーカイブの容量も必要。
- 初回セットアップは 32 GiB 以上空いているローカルの D: を優先し、無ければ C: の
  `bz/mk` を選ぶ。選択は `%LOCALAPPDATA%\mozc-ko\cache-v2.location` に保存して再利用する。
  bazel-remote は 11 GiB で削除を始め、削除待ちのファイルを含めた 12 GiB のハード上限で
  書き込みを拒否する。共有リポジトリキャッシュには同一ドライブのハードリンクを使う。
  上限はアクションキャッシュに適用される。リポジトリ展開、ローカルで生成した出力、
  必要なダウンロードには別途容量が必要になる。
- 2026-12-04 に CAS、repository cache、output root を `C:/bz/mk` から `D:/bz/mk` へ移した
  （C: はオーナーの Docker などが使うため）。`remote.bazelrc` の
  `--output_user_root` と `--repository_cache` は D: を指す。旧 output base の external
  参照を壊さないよう、`C:/bz/mk/repository` と `C:/bz/mk/out/cache` は D: への
  ジャンクションとして残している。新しいビルドは
  `--output_user_root=D:/bz/mk/out` を明示する。

```powershell
.\tools\ko\clean_bazel_outputs.ps1         # 削除候補とサイズを表示
.\tools\ko\clean_bazel_outputs.ps1 -Delete # 記録されたワークスペースが消えた output base を削除
.\tools\ko\clean_bazel_outputs.ps1 -OutputUserRoot "$env:MOZC_BAZEL_STORAGE/out"
```

サイズは通常ファイルの合計。スクリプトは Bazel の `DO_NOT_BUILD_HERE` を使い、
削除の直前にもワークスペースの存在を確認する。

## キャッシュあり/なしの比較

共有キャッシュの効果は、同じ worktree・同じターゲットを空の output base で 2 回
実行して比べる。1 回目は共有 bazel-remote、2 回目は remote / disk の action cache を
無効にする。リポジトリキャッシュは両方で共有し、外部アーカイブの取得時間を揃える。
PowerShell は `-NoProfile` で起動し、N: は使わない。

```powershell
$storage = (Get-Content "$env:LOCALAPPDATA\mozc-ko\cache-v2.location" -Raw).Trim()
$cacheRc = Join-Path $env:TEMP 'mozc-cache.bazelrc'
$noCacheRc = Join-Path $env:TEMP 'mozc-nocache.bazelrc'
@(
  "common --repository_cache=$storage/repository"
  'common --experimental_repository_cache_hardlinks'
  'build --disk_cache='
  'build --remote_cache=http://127.0.0.1:17691'
  'build --remote_download_toplevel'
  'build --jobs=4'
  'build --local_resources=memory=4096'
) | Set-Content -LiteralPath $cacheRc
@(
  "common --repository_cache=$storage/repository"
  'common --experimental_repository_cache_hardlinks'
  'build --disk_cache='
  'build --jobs=4'
  'build --local_resources=memory=4096'
) | Set-Content -LiteralPath $noCacheRc

$targets = '//hangul:all', '//hanja:dictionary_test', '//ko_predict:predictor_test'

# あり: 共有キャッシュ (warm)
pwsh -NoProfile -File D:/bz/with-slot.ps1 bazelisk --nohome_rc `
  "--bazelrc=$cacheRc" "--output_base=D:/bz/ab/warm" test `
  --config=release_build --build_tests_only --nocache_test_results @targets

# なし: action cache を持たない一時 bazelrc と空の output base
pwsh -NoProfile -File D:/bz/with-slot.ps1 bazelisk --nohome_rc `
  "--bazelrc=$noCacheRc" "--output_base=D:/bz/ab/cold" test `
  --config=release_build --build_tests_only --nocache_test_results @targets
```

比較する値は Bazel の `INFO: Elapsed time`、`INFO: N processes:` の
remote cache hit / local、終了後の output base のサイズ、プロセスツリーの
ピーク RAM。output base のサイズは reparse point を除いて数える。

```powershell
$base = 'D:/bz/ab/cold'
$bytes = (Get-ChildItem $base -Recurse -File -Force -ErrorAction SilentlyContinue |
  Where-Object { -not ($_.Attributes -band [IO.FileAttributes]::ReparsePoint) } |
  Measure-Object Length -Sum).Sum
'{0:N2} GiB' -f ($bytes / 1GB)
```

空き容量が 20 GiB を下回るドライブでは `with-slot.ps1` がビルドを待機させる。
共有 bazelrc はキャッシュのあるドライブ（現在は D:）も確認するため、output base を
別のドライブに置いて比較するときは、上の一時 bazelrc のように設定を分ける。

## Anaconda と Qt

`PATH` に `anaconda3\Library\bin` があると、Qt の CMake が Anaconda の zstd を見つけ、
`Qt6Core.dll` を `zstd.dll` にリンクすることがある。Bazel の genrule は最小限の
PATH で動くため、その状態では `uic.exe` が起動できない。
エラーには `api-ms-win-crt-locale-l1-1-0.dll` が表示されることもある。

確認には `dumpbin /dependents src\third_party\qt\bin\Qt6Core.dll` を使う。
`zstd.dll` が出る場合は、Anaconda を外した PATH で構築した依存セットを使う。

## Phase 0 の参考実測

2026-12-02 の単体 worktree では `update_deps.py` に 2 分 37 秒、Qt リリースビルドに
6 分 52 秒、パッケージ化に 9 分 57 秒かかった。パッケージ化は直前に失敗したビルドから
約 2,400 アクションを再利用している。
