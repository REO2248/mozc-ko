# mozc-ko Windows ビルド手順(Phase 0 実績)

上流の [build_mozc_in_windows.md](build_mozc_in_windows.md) に沿って、
未改変のフォーク(`022575cac`)を開発機の Windows でビルドした記録。
CI は使わず、この手順を手元で再現する前提。

M2 以降も同じビルドコマンドを使う。成果物名は
`src/bazel-bin/win32/installer/mozc-ko.msi`。
インストールと実機確認は [Windows 版のインストール](install-ko.md) を参照。

## 結果

- 成功: `bazelisk build package --config release_build`
- 実施日: 2026-12-02
- 成果物:
  - インストーラ: `src/bazel-bin/win32/installer/Mozc64.msi`(約 26 MB)
  - TSF (TIP) DLL: `src/bazel-out/x64_windows-opt-ST-*/bin/win32/tip/mozc_tip64.dll`, `mozc_tip32.dll`
  - その他: `mozc_broker.exe`, `mozc_renderer.exe`, `mozc_cache_service.exe`
    (同じく `src/bazel-out/x64_windows-opt-ST-*/bin/` 以下。`ST-` の後のハッシュは構成ごとに変わる)

## 環境・ツールのバージョン

| 項目 | バージョン |
|---|---|
| OS | Windows 11 Pro 10.0.26300 (x64, 20 論理コア) |
| Visual Studio | 2022 Community 17.14 (MSVC 14.44.35207, ATL 含む) |
| Windows SDK | 10.0.26100.0 |
| Python | 3.14.0 (`C:\Python314`)。Anaconda 3.12.7 は使わない(後述) |
| .NET SDK | 9.0.321 |
| Bazelisk / Bazel | 1.29.0 / 9.0.2 (`src/.bazeliskrc` で固定) |
| CMake | 4.0.3 |
| `update_deps.py` が取得 | LLVM (clang-cl) 23.1.6, MSYS2, Ninja 1.11.0, Qt 6.9.1 |

新たにインストールしたものはない(必要なものは既に入っていた)。
ARM64 向けの VS コンポーネントは x64 ビルドでは不要。

## 手順

Git Bash で `src` に移動して実行する。**最初に Anaconda を PATH から外す**(落とし穴 1 を参照)。

```sh
cd src
export PATH=$(echo "$PATH" | tr ':' '\n' | grep -v -i anaconda | paste -sd:)

python build_tools/update_deps.py                          # 約 2.5 分
python build_tools/build_qt.py --release --confirm_license # 約 7 分
bazelisk build package --config release_build              # 約 10 分(クリーン時)
```

PowerShell の場合は、`$env:PATH` から `anaconda3` を含むエントリを取り除いてから同じコマンドを実行する。

## 所要時間(今回の実測)

| 工程 | 時間 |
|---|---|
| `update_deps.py` | 2 分 37 秒 |
| `build_qt.py`(PATH 修正後の再ビルド) | 6 分 52 秒 |
| `bazelisk build package`(成功した回) | 9 分 57 秒(Bazel 計測 596 秒) |
| 合計(成功経路のみ) | 約 20 分 |

作業全体では失敗した回(Qt 6 分 22 秒 + Bazel 1 分 34 秒)を含めて約 28 分かかった。
同じマシンで別のビルドが並行して走っていたため、単独で実行すればもう少し速いはず。
Bazel の成功した回は、失敗した回のキャッシュ(約 2,400 アクション)を再利用している。

## ディスク使用量

- `src/third_party`: 約 1.7 GB(LLVM, MSYS2, Qt ソース/ビルド)
- Bazel の output base (`C:\Users\<user>\_bazel_<user>\<hash>`): 約 1.9 GB

## 落とし穴

### 1. Anaconda の `zstd.dll` が Qt に混入して `uic.exe` が起動しない

症状(Bazel 実行時):

```
ERROR: .../gui/post_install_dialog/BUILD.bazel:49:12: Executing genrule //gui/post_install_dialog:uic_post_install_dialog failed: (Exit 127)
.../+new_local_repository+qt_win/bin/uic.exe: error while loading shared libraries: api-ms-win-crt-locale-l1-1-0.dll: cannot open shared object file: No such file or directory
```

エラーメッセージに出る DLL 名は実際の原因ではない。
`PATH` に `anaconda3\Library\bin` があると、`build_qt.py` 実行時に Qt の CMake が
Anaconda の zstd を見つけて `Qt6Core.dll` を `zstd.dll` にリンクしてしまう。
Bazel の genrule は最小限の PATH(MSYS2 + `C:\WINDOWS\System32` 程度)で動くため、
そこでは `zstd.dll` が見つからず `uic.exe` が起動できない。

確認方法: `dumpbin /dependents src\third_party\qt\bin\Qt6Core.dll` の出力に `zstd.dll` があればこの状態。

対処: Anaconda を PATH から外し、`src/third_party/qt` を削除してから `build_qt.py` をやり直す。
その後は `bazelisk build` もそのまま通る。

### 2. その他

- コンパイル中の警告(`-Wnontrivial-memcall`、abseil の `-Wdeprecated-attributes` など)は無害。
- `BAZEL_VC` 環境変数は VS 2022 Community を指していた。VS 2019 Build Tools も入っているが影響はなかった。
- ディスクの空き容量は C: / D: ともに約 55 GB しかなかったが、合計約 4 GB で収まった。
