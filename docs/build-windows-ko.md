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
`src` から未使用のパスを指定してビルドする。

```powershell
bazelisk "--bazelrc=$env:LOCALAPPDATA\mozc-ko\shared.bazelrc" "--output_base=$env:LOCALAPPDATA\mozc-ko\bazel-after-atl" build //:package --config release_build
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

PowerShell 7 で worktree のルートから実行する。

```powershell
.\tools\ko\setup_worktree.ps1
Set-Location src
bazelisk "--bazelrc=$env:LOCALAPPDATA\mozc-ko\shared.bazelrc" build //:package --config release_build
```

セットアップは `src/third_party` に共有依存関係へのジャンクションを作成し、そのシェルの
PATH から Anaconda を外す。`BAZEL_VC` が未設定なら、ATL が入った Visual Studio を検出する。
新しいビルド用シェルでも同じ環境を設定するには、セットアップを再実行する。
共有依存関係が揃った状態では、第 2 worktree のセットアップに約 2.5 秒かかった。
既に個別に展開した依存ディレクトリがある場合は、退避してから実行する。
共有先を更新する場合はセットアップスクリプトで新しいバージョンを初期化する。
ジャンクションを作成した worktree で `update_deps.py` や `build_qt.py` を直接実行すると、
共有依存関係に影響する。

ユーザー別の `%LOCALAPPDATA%\mozc-ko\shared.bazelrc` を `--bazelrc` で読み込むと、
`--disk_cache` と `--repository_cache` が `%LOCALAPPDATA%\mozc-ko\bazel` 以下を使う。
1 ビルドあたりの既定値は `--jobs=4`。20 論理コアの開発機で同時に多数をビルドする場合は、
ワーカー数に合わせてコマンド行から `--jobs` を調整する。
Bazel の output base には worktree ごとの既定パスが割り当てられる。
[Bazel の出力ディレクトリ](https://bazel.build/remote/output-directories)

## ディスク使用量と掃除

- worktree ごとにソース約 170 MiB と Bazel の output base の容量が必要。
  Phase 0 の output base (`%USERPROFILE%\_bazel_<user>\<hash>`) は約 1.9 GB。
- 共有領域に取り込んだビルド済み依存関係は約 1.44 GiB。
  ソースから初回構築する場合は Qt ソースやダウンロードアーカイブの容量も必要。
- 共有ディスクキャッシュの掃除は 12 GiB を目安に Bazel がアイドル時に行う。
  リポジトリキャッシュと worktree の出力は別途容量を確保する。

```powershell
.\tools\ko\clean_bazel_outputs.ps1         # 削除候補とサイズを表示
.\tools\ko\clean_bazel_outputs.ps1 -Delete # 記録されたワークスペースが消えた output base を削除
```

サイズは通常ファイルの合計。スクリプトは Bazel の `DO_NOT_BUILD_HERE` を使い、
削除の直前にもワークスペースの存在を確認する。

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
