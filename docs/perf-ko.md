# Windows 韓国語入力の性能計測

通常打鍵の追加時間は温間で p95 2 ms 以下、p99 5 ms 以下を目安とする。
韓国語機能の追加常駐・ピークメモリの目安は約 20 MiB。
研究メモの `roadmap.md` と `predict-mozc-internals.md` を参照。

## 再現手順

Windows x64 のデスクトップセッションで、PowerShell 7 を使う。
対象の `mozc-ko` サーバーとレンダラーが起動していない状態で実行する。
TIP は DLL のクラスファクトリから直接生成するため、MSI や COM 登録は不要。

```powershell
.\tools\ko\setup_worktree.ps1
Push-Location src
bazelisk --output_user_root=D:/bz/perf build --config release_build --jobs=4 `
  --disk_cache=D:/bz/shared-disk --repository_cache=D:/bz/shared-repository `
  //win32/tip:korean_tsf_test //win32/tip:mozc_tip64 `
  //renderer/win32:win32_renderer_main //server:mozc_server_win
Pop-Location
pwsh -NoProfile -File .\tools\ko\measure_perf.ps1 -Runs 5
```

スクリプトは許可された論理 CPU のうち番号の小さい 2 個を使い、優先度を
Below Normal に設定して子プロセスに継承させる。各測定は別プロセスで起動する。
CPU クロック、RAM 容量、ストレージには制限を加えない。
共有の Windows ファイルキャッシュは消去しない。初回値はプロセス内の初期化前から測る。

- TIP 起動は、フォーカス中の文書を持たない TSF マネージャーを用意した後の
  `ActivateEx` と、DLL ロードから同じ時点までの両方を測る。
- 打鍵は実 TSF コンテキストとテスト用テキストストアを使用する。二ボル式の
  `gkrry rkdy 123 ` を候補オン／オフで交互に送り、同じ位置の所要時間の差を取る。
  各起動につき同期 1,050 対、同期ロック拒否後に非同期で完了する経路は 150 対。
  それぞれの起動内で nearest-rank パーセンタイルを求める。
- 候補窓は `학교` の直後の Space で初めて候補を要求し、別プロセスの
  レンダラーから有効な表示受領を取り、トップレベル窓の可視性を確認する。
- 漢字キーは選択した `학교` の初回変換と、周辺文脈あり／なしの温間各 200 回を測る。
  初回のキー時間には辞書の mmap と検証が入る。候補窓の描画は別測定。
  辞書検証を個別に測る回では `hanja.bin` のマッピングも含める。
- 予測と形態素の単体値は、試験データを mmap した後からモデルの検証と
  初期化が終わるまで。分かち書きは埋め込みモデルの初回チェックサムと最初の
  クエリを含む。予測は所有コピーと共有ビューを別プロセスで交互に測る。
- 常駐は Windows の Working Set、Private Commit はプロセスの私有コミット量。
  サーバーは起動後 5 秒のアイドル時、レンダラーは最初の候補の表示受領直後。
  これらの絶対量と韓国語機能の追加分は別の指標。
