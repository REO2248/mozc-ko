# Windows のアクセシビリティ確認

テストには Windows 11 VM のテストユーザーと、このブランチを含む MSI を使う。候補の表示内容、Narrator の発話、UI Automation (UIA) の値を記録する。設定や辞書を編集する手順は VM のテスト用データで行う。

## 自動検査

Windows の対話デスクトップで、作業ツリーをセットアップした PowerShell 7 から実行する。

```powershell
. .\tools\ko\setup_worktree.ps1
Set-Location src
bazelisk "--bazelrc=$env:LOCALAPPDATA\mozc-ko\shared.bazelrc" test --config release_build --test_output=errors //renderer/win32:candidate_accessibility_test //renderer/win32:win32_renderer_util_test
$qtBin = (Resolve-Path third_party/qt/bin).Path
bazelisk "--bazelrc=$env:LOCALAPPDATA\mozc-ko\shared.bazelrc" test --config release_build "--test_env=PATH=$qtBin;$env:Path" //gui/dictionary_tool:context_menu_selection_test
```

`candidate_accessibility_test` は別スレッドと別プロセスの UIA クライアントで候補ウィンドウを調べる。96・120・144・168・192 DPI で、行の UIA 境界矩形を描画に使う矩形と照合する。別プロセスでは Window パターン、選択通知の本文と件数、連続更新、閉じる直前の更新、ページ切替・閉じる・再表示・破棄での行の失効を検査する。`//gui/dictionary_tool:context_menu_selection_test` は、Ctrl+矢印で現在位置だけを移したときにメニューが正しい行を操作対象にすることを確認する。

## Narrator とキーボード

1. Win+Ctrl+Enter で Narrator を起動し、韓国語の音声を選ぶ。メモ帳で mozc-ko に切り替え、`수` など候補が複数ページある読みを入力し、한자 キーで変換する。右 Ctrl で代替する場合は、設定でそのキーを有効にする。開いた時点で選択中の漢字と 뜻・음 が分かることを確認する。
2. 上下矢印で候補を移動し、Page Down／Page Up でページを移動する。新しい候補だけが読み上げられ、編集中の入力欄にフォーカスが留まることを確認する。数字キーおよび Enter の確定、Esc による取消しを個別に試す。入力欄にフォーカスを残したまま、UIA クライアントから候補の Window パターンの Close を呼ぶ。候補が閉じ、続けて Enter を押しても元のハングルが漢字に置き換わらないことを確認する。上下矢印を連打した直後に Esc を押し、閉じた候補を読み上げないことを確認する。入力欄を移る操作や別アプリに切り替える操作でも同じように確認する。
3. 韓国語入力の提案を表示する。提案が未選択の間は入力を続けられること、Tab で選択を開始して上下矢印を押すと、選択した候補の内容が分かることを確認する。
4. 韓国語設定ページで Tab と Shift+Tab を使い、ページ全体とダイアログの操作ボタンを一巡する。フォーカス中の項目がスクロール領域内に表示され、項目名と値、チェック状態を読めることを確認する。コンボを矢印で変更し、Space でチェックを切り替える。履歴消去の確認を Esc で閉じ、フォーカスがボタンに戻ることを確認する。
5. 辞書ツールで Tab を押し、ツールバー、辞書一覧、辞書項目の表を操作する。上下矢印で辞書を選び、表は矢印で移動して F2 で編集する。読み、単語、品詞、コメントの列名と値が分かることを確認する。表または辞書一覧にフォーカスを置き、Shift+F10 またはメニューキーで現在項目のメニューを表示する。ツールの Sort by で列を選び、続けて同じ列を選ぶと並べ替え順が反転することを確認する。Ctrl+F で検索し、表以外の場所で Delete を押しても項目が消えないことを確認する。

## UIA ツリーと表示倍率

辞書の行 A を選択して Ctrl+↓ で現在位置だけを行 B に移す。Shift+F10 の削除確認に行 B の単語が表示されることを確認し、テスト辞書で確定して行 A が残ることを確認する。複数選択した行の一つに現在位置を置いてメニューを開く場合は、選択済みのすべての行が対象になる。

Accessibility Insights for Windows の Live Inspect で、候補 HWND（クラス `MozcKoCandidateWindow`）を調べる。入力フォーカスを動かすと候補が閉じるため、候補 HWND を探すときはアプリ間を切り替えずに検査する。ルートは `AutomationId=MozcCandidates` の List。表示中の各 ListItem で `Name` に候補と注釈、`HelpText` に注釈、`AcceleratorKey` に数字キー、`PositionInSet` と `SizeOfSet` に全候補中の位置と件数が入る。ルートの Window パターンと読み取り専用の Value パターンを確認する。Value は選択中の候補名と注釈を返し、未選択なら空になる。選択の変更は入力欄のキーボードで行う。閉じたリストの行はツリーに残らない。設定ページのコンボと辞書一覧／表では、それぞれの役割と空でない名前を確認する。

- 設定 → アクセシビリティ → コントラスト テーマで、暗いテーマと明るいテーマを各 1 種類試す。通常行と選択行の文字、注釈、選択枠、スクロール位置、設定と辞書ツールのフォーカスが判別できることを確認する。テーマは対象ウィンドウを開いたまま切り替える。
- 100・125・150・175・200% で候補、設定、辞書ツールの文字切れとフォーカス表示を確認する。候補リストの端を画面の端に寄せ、表示される行と UIA 境界矩形を照合する。
- 100% と 200% のモニターを並べ、入力アプリ、設定、辞書ツールをそれぞれ両方向へ移動する。入力欄で再度候補を開き、文字サイズ、キャレットに対する位置、行の UIA 境界矩形が移動先と一致することを確認する。
- 結果には Windows ビルド、音声、表示倍率、コントラスト テーマ、アプリ名、候補名と発話内容を残す。候補表示から選択読み上げ開始までの時間を比較する場合は、同じ環境で 10 回記録し、中央値と最大値を報告する。
