# Gitea Actions CI 構成案（Linux Docker / Windows ランナー・共有キャッシュ）

> Note (2026-12): CI moved to GitHub Actions (`.github/workflows/`). This proposal remains historical background for remote-cache ideas.

`mozc-ko` の Gitea Actions において、Linux ランナー（Docker）と Windows ランナーを併用し、
同一の Bazel リモートキャッシュを安全かつ高効率に共有するための提案である。
（`REO2248/gitea-ci` ブランチの `.gitea/workflows/`・`.gitea/ci/` および `tools/ko/` の実装を前提とする。）

## 1. ランナー要件

### 1.1 Linux ランナー（Docker コンテナ）

ベースイメージは `ubuntu-latest` 互換（`docker.gitea.com/runner-images:ubuntu-latest`）を想定し、
`src/.bazeliskrc` で固定された Bazel `9.0.2`（SHA-256 検証付き）を使用する。

- **Linux ネイティブビルド用パッケージ**:
  `build-essential`, `clang`, `curl`, `dpkg-dev`, `fcitx5`, `fcitx5-modules`,
  `fcitx5-modules-dev`, `libfcitx5core-dev`, `libicu-dev`, `libibus-1.0-dev`,
  `qt6-base-dev`, `pkgconf`, `python3`, `unzip`, `zip`, `zstd`
- **Windows クロスビルド（`--config=xwin`）追加パッケージ**:
  `clang-tools`, `lld`, `llvm`, `file`, `msitools`, `wine`, `wine64`, `xvfb`, `xauth`、
  および `xwin`（`0.10.0`、SHA-256 検証）で展開する MSVC CRT / ATL / Windows SDK sysroot（`/opt/mozc-xwin`）
- **リソース・マウント**:
  - 1 ジョブあたり `--jobs=4`、`--host_jvm_args=-Xmx3g`、`--local_resources=memory=4096`（推奨コンテナ RAM 8 GiB 以上）。
  - リポジトリキャッシュ（`--repository_cache`）と `xwin` sysroot（`/opt/mozc-xwin`）はホスト側ボリュームのバインドマウントまたは `actions/cache@v4` で永続化する。
  - `--remote_cache` を使うため、Docker コンテナからキャッシュホストへ到達できるネットワーク設定（`host.docker.internal` またはプライベート LAN / VPN 経路）が必要。

### 1.2 Windows ランナー（ネイティブホスト / VM）

Linux 上の `xwin` では Windows 版 Qt（`qt_win`）のビルド、WiX による ICE 検証、実機 MSI
インストール・アンインストール、およびライブ TSF テストが実行できないため、ネイティブ Windows ランナーが必要になる。

- **OS・ツールチェーン**:
  - Windows 10/11 または Windows Server 2022+（x64）
  - Visual Studio 2022（または Build Tools 2022）で MSVC x86/x64 ツールセットと
    **C++ ATL（`Microsoft.VisualStudio.Component.VC.ATL`）**、Windows SDK（`10.0.26100.0` 相当）を導入
  - Python 3.12+（Qt ビルド時に Anaconda の `zstd.dll` をリンクしないよう `PATH` から Conda 系を除外）、.NET SDK、CMake、Bazelisk
- **共有依存関係とワークスペース管理**:
  - 初回のみ `tools/ko/setup_worktree.ps1 -AcceptQtLicense` で `%LOCALAPPDATA%\mozc-ko\deps\<arch>-<hash>`（LLVM・MSYS2・Ninja・Qt 6.9.1、約 1.44 GiB）を構築してランナーイメージに焼き込む。各ジョブはジャンクションで参照する。
  - 同一ホスト上で複数ランナーや開発ワーカーと共存する場合は `D:/bz/with-slot.ps1` を経由し、空き RAM・空きディスクを確認して並列実行数を制限する。
  - ジョブ終了後や定期メンテナンスで `tools/ko/clean_bazel_outputs.ps1 -Delete` を実行し、削除済みワークスペースの output base を回収する。

## 2. 実行ジョブ構成

| ジョブ | ランナー | トリガー目安 | 主なコマンド / ターゲット | 検証内容と成果物 |
| --- | --- | --- | --- | --- |
| `linux-native` | Linux (Docker) | 全ブランチ push / PR | `bazel test -c opt //unix/fcitx5:... //session:korean_session_test //session:korean_suggestions_test //hangul:all //hanja:all //ko_morph:all //ko_predict:all //ko_rewriter:tests //ko_spacing:all //ko_typo:all` + `packaging/linux/build-deb.sh` | Fcitx5 `.so`・サーバー・韓国語単体テスト、`.deb` 生成、`src/unix/fcitx5/headless_test.sh` |
| `linux-xwin` | Linux (Docker) | 全ブランチ push / PR | `bazel build --config=xwin --config=release_build //win32/tip:mozc_tip{64,32} //server:mozc_server_win ...` + Wine テスト | Windows バイナリのコンパイル確認、Wine 下での韓国語テスト、参照 MSI がある場合は `compare-msi.py` によるテーブル比較 |
| `windows-package` | Windows (ネイティブ) | `master` push・リリース・Windows 変更 PR / 手動 | `bazelisk build //:package --config=release_build` + `bazelisk test //hangul:all //hanja:dictionary_test //ko_predict:predictor_test //win32/tip:korean_tsf_test` | 実機用 `src/bazel-bin/win32/installer/mozc-ko.msi`、TSF 統合テスト、`tools/ko/test_uninstall.ps1 -CheckSequence` |
| `windows-msi-smoke` | Windows (使い捨て VM) | リリース / `installer` 変更時 | `tools/ko/test_uninstall.ps1 -MsiPath ...` | 実際の MSI インストール・アンインストール・HKLM/HKCU/言語リスト残留確認 |

- **使い分けの狙い**: 普段の push / PR では高速・軽量な Linux（`linux-native` + `linux-xwin`）を先行させ、Windows ランナーは実機 Qt ビルド・TSF テスト・MSI 生成・参照 MSI 更新（`windows-inputs.json`）など Windows 固有の検証に集中させる。

## 3. 同一リモートキャッシュの共有方式

### 3.1 構成トポロジー

現行の `actions/cache@v4`（ジョブごとの tarball 圧縮・展開と `report.py` による手動サイズ削減）を置き換え、
`bazel-remote`（v2.6.4 以降のピン留め・SHA-256 検証済み・Apache-2.0）を 1 台の常駐サービスとして運用する。

- **ローカル開発機と同一ホストに置く場合**:
  - WSL の `127.0.0.1:17691` バインドのままでは別マシンのランナーや Docker コンテナから接続できないため、
    CI 共有用サーバー（またはホストのプライベート/Tailscale IP）上で `bazel-remote` を待ち受けさせ、
    gRPC（`--grpc_address`）または HTTPS リバースプロキシ（TLS + 認証）経由で公開する。
- **容量上限とストレージ**:
  - `--max_size` / `--max_size_hard_limit` によりハード上限を強制する（例: 共有 CI+ローカル用途では 20〜40 GiB、zstd 圧縮有効）。
  - Linux 側 `report.py` の手動ファイル削除は不要になる。

### 3.2 Linux と Windows 間のキャッシュ共有範囲と Bazel 設定

1. **何が共有され、何が分離されるか**
   - Bazel の Action Cache（AC）は実行環境・ツールチェーン（Linux GCC/Clang、Linux `xwin`、Windows `clang-cl`）やターゲット構成のハッシュを含むため、**OS・コンパイラをまたいだコンパイル済み `.o`/`.obj` の相互ヒットは発生しない**。
   - 一方で Content-Addressed Storage（`cas.v2`）は内容ハッシュ単位で重複排除されるため、同一ソース・データ入力やプラットフォーム非依存の生成データは同一 CAS 内で重複保存されない。
   - **同一種別ランナー間・ブランチ間**（例: 複数の Linux `fcitx5` ジョブ間、複数ワークツリー / Windows ランナー間）では AC と CAS の双方が直接ヒットし、1 ビルド分の生成物しかキャッシュに載らない。

2. **共通の Bazel フラグ**
   - `--remote_cache=<endpoint>` と `--remote_download_toplevel`: 中間 `.obj`・`.lib` を各ランナーのローカル output base に展開せず、テスト実行ファイルと最終成果物（`.deb` / `mozc-ko.msi` / `windows/` バイナリ）のみを取得する。
   - `--disk_cache=`（無効化）: `bazel-remote` との二重保持を防ぐ。
   - `--repository_cache=<local_persistent_dir>` + `--experimental_repository_cache_hardlinks`: 外部モジュールアーカイブはランナーホスト側の永続ディレクトリに保持する（Linux Docker はホストボリュームをマウント、Windows ランナーはキャッシュと同一ドライブに配置）。

3. **書き込み権限・キャッシュ汚染対策**
   - `master` や保護ブランチ（または信頼済み内部ワーカー）のジョブには書き込み可能な資格情報で `--remote_upload_local_results=true` を付与する。
   - 外部 PR や未レビューの実験ブランチを実行する場合は `--remote_upload_local_results=false`（読み取り専用）とするか、環境変数・ワークフロー変更時にキーを分離する（例: `--remote_instance_name=linux-native` / `linux-xwin` / `windows` を分けて AC 衝突や汚染を防ぐ）。

### 3.3 実測値との対応

開発機では `bazel-remote` v2.6.4 を WSL 上で動かし、`--max_size=11` /
`--max_size_hard_limit=12` GiB で運用した。3 worktree の同時ビルド後、共有 CAS は
1.3 GiB、各 output base は 0.4〜1.6 GiB に収まった（`research/build-cache.md`）。
CI では同時ジョブ数と保持期間が大きいため、同じ設定ではなく専用ホストで
40 / 48 GiB 程度を上限にする。

## 4. CI でのキャッシュサービス運用

### 4.1 配置と容量

- **専用ホスト / VM**（Linux、4 vCPU・8 GiB RAM・100 GiB SSD 以上）に
  `bazel-remote` v2.6.4（リリース tarball を SHA-256 で固定）を常駐させる。
  `--dir /var/lib/bazel-remote --max_size 40 --max_size_hard_limit 48` とし、
  ディスクは OS と分ける。ローカル開発機のキャッシュとは別インスタンスにする。
- 待ち受けはプライベート LAN または Tailscale の IP に限定し、前段に TLS 終端
  （Caddy / nginx）と認証（Basic 認証または mTLS）を置く。インターネットには公開しない。
- `GET /status` を 1 分間隔で監視し、`CurrSize` が上限に張り付いていないか、
  削除が追いついているかを確認する。CI 側でもビルド前後の `CurrSize` をログに残す。

### 4.2 ジョブから見た設定

Linux・Windows のどちらも、リポジトリの `.bazelrc` ではなくランナーの
環境変数 / ジョブ定義から次を渡す（認証情報をコミットしない）。

```
--remote_cache=https://bazel-cache.example.internal
--remote_instance_name=ci-linux-native   # linux-xwin / windows は別名
--remote_download_toplevel
--remote_upload_local_results=true       # 信頼済みブランチのみ
--repository_cache=/var/cache/mozc-ko/repository
--experimental_repository_cache_hardlinks
--disk_cache=
--jobs=4 --local_resources=memory=4096
```

- Linux Docker ジョブは `${{ github.workspace }}` の外にあるホストボリュームを
  `--repository_cache` にマウントする。`actions/cache@v4` の tarball（4 GiB 上限、
  `report.py` による間引き）は廃止する。
- Windows ランナーは `%LOCALAPPDATA%\mozc-ko\` ではなく、ジョブ専用の
  永続ディレクトリ（例 `C:\ci-cache\repository`）を使う。
- 外部 PR は `--remote_upload_local_results=false` にする。読み取り専用でも
  AC/CAS のヒットは得られるため、フォークからのビルドも高速化できる。
- 同じコミットを再実行したときの `INFO: N processes: ... remote cache hit` を
  受け入れ指標にする（目安: コンパイル・テストの 8 割以上）。

### 4.3 ランナー実装上の注意

Gitea Actions の上流 `act_runner` は Linux コンテナでの実行が基本で、
ネイティブ Windows ジョブは追加の対応状況を確認する必要がある。導入時点で
未対応なら、Windows 検証は既存の Windows ホスト / VM 上のスケジュール実行
（Gitea API で commit status を更新）とし、対応後にラベル `windows` の
セルフホストランナーへ移す。いずれの場合も Gitea 側のランナー登録設定は
この提案では変更しない。

## 5. ジョブとランナーの具体像

| ジョブ | ランナー | 実行内容 | 成果物 |
| --- | --- | --- | --- |
| `linux-native` | Linux Docker（`x64`） | Fcitx5 アドオン、サーバー、韓国語 Bazel テスト、`.deb`、抽出パッケージのヘッドレステスト | `.deb`、テストログ、BEP |
| `linux-xwin` | Linux Docker（`x64`） | `--config=xwin` で TIP / サーバー / レンダラーをビルド、Wine で韓国語テスト | Windows バイナリ、テストログ |
| `windows-package` | ネイティブ Windows（VS2022 + ATL + Qt、`windows` ラベル） | `//:package --config=release_build`、`//win32/tip:korean_tsf_test`、MSI の中身検証 | `mozc-ko.msi`、TSF テストログ |
| `windows-msi-smoke` | 使い捨て Windows VM（手動 / リリース時） | `test_uninstall.ps1` でインストール・アンインストール・レジストリ残留を確認 | 検証ログ |

- Linux の 2 ジョブは同じ Docker イメージ digest を使い、`--remote_instance_name`
  だけを分ける。イメージが変わると AC キーも変わるため、digest をジョブ間で固定する。
- Windows ジョブは 1 ホスト 1 ジョブを基本とし、共有ホストで開発ビルドと同居する
  場合だけ `D:/bz/with-slot.ps1` を通して RAM / ディスクの空きを確認する。
  専用 VM ではスロット制御なしで `bazelisk` を直接呼んでよい。
- どのジョブも最後に `tools/ko/clean_bazel_outputs.ps1 -Delete` 相当の後始末を行い、
  失敗ジョブの output base を翌日まで残さない。キャッシュ本体は削除しない。

## 6. 導入順序と受け入れ条件

1. キャッシュホストを構築し、`/status` と容量上限を確認する（ランナー登録はしない）。
2. `linux-native` を読み取り専用（`--remote_upload_local_results=false`）で
   `--remote_cache` に向け、既存の `actions/cache` と比べて失敗がないことを確認する。
3. 信頼済みブランチのみ書き込みを許可し、同じコミットの 2 回目実行で
   リモートキャッシュヒット率と時間を記録する。
4. `linux-xwin`、次いで Windows ジョブを同じホストに向ける。Windows は
   MSI の生成・ICE・TSF テストが通るまで書き込みを許可しない。
5. 受け入れ条件: 同一コミット再実行でテストジョブの 8 割以上がリモートヒット、
   `CurrSize` が上限以下、`.deb` と `mozc-ko.msi` が成果物として取得できる、
   キャッシュ停止時にジョブがローカル実行へフォールバックして失敗しない。

リスクと対策: キャッシュ汚染は instance 名の分離と読み取り専用 PR で防ぐ。
容量枯渇はハード上限と監視で防ぐ。Bazel / ツールチェーンの更新でヒット率が
落ちるため、`src/.bazeliskrc` のバージョンとランナーイメージの digest を
セットで更新し、更新直後のヒット率を記録する。
