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

ATL の導入前に Bazel を実行していた場合は、従来のツールチェーン検出結果に
ATL が含まれないことがあります。セットアップをやり直し、D: 上の未使用の
出力ルートでビルドしてください。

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

PowerShell 7 で worktree のルートからセットアップします。
[Bazel の出力先設定、MSI ビルド、テスト](mozc-ko-development.md#windows-msi)
に従ってください。Bazel の出力とキャッシュは `D:/bz/<worktree-name>` 以下に置き、
JVM を `-Xmx3g`、並列ジョブを 4 に制限します。同時に一つのビルドを実行し、
作業が終わったら同じ設定で `bazelisk shutdown` を実行します。

セットアップは `src/third_party` に共有依存関係へのジャンクションを作成し、そのシェルの
PATH から Anaconda を外す。`BAZEL_VC` が未設定なら、ATL が入った Visual Studio を検出する。
新しいビルド用シェルでも同じ環境を設定するには、セットアップを再実行する。
共有依存関係が揃った状態では、第 2 worktree のセットアップに約 2.5 秒かかった。
既に個別に展開した依存ディレクトリがある場合は、退避してから実行する。
共有先を更新する場合はセットアップスクリプトで新しいバージョンを初期化する。
ジャンクションを作成した worktree で `update_deps.py` や `build_qt.py` を直接実行すると、
共有依存関係に影響する。

## ディスク使用量

- Worktree のソースと Bazel 出力用の空き容量を D: に用意します。Phase 0 では
  ソースは約 170 MiB、単体の Bazel output base は約 1.9 GB でした。
- 共有領域に取り込んだビルド済み依存関係は約 1.44 GiB でした。初回構築では
  Qt のソースやダウンロードアーカイブの容量も必要です。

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
