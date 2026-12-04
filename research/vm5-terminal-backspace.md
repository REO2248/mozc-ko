# Windows Terminal Backspace 調査 (vm5)

基点: `origin/master` `53b2d6ae3fc56b652296136224e95cd0ed722dca`、インストール TIP SHA256 `efef7585f0b6aa5f9ace2e8ea8273d792ea3e5f58bb1251f01807d89521025f5`。
実機は Windows Terminal 1.25.3131.0。パッケージ版が起動できない状態だったため `Appinfo` サービスを有効化して確認した（portable 版でも結果は同じ）。

## 結果

クリーンな入力行では報告された失敗は再現しない。

| 入力 | 結果 |
| --- | --- |
| `gks` | `한` |
| Backspace 1回 | `하` |
| Backspace 2回 | `ㅎ` |
| Backspace 3回 | 空 |

`gksrmf`→`한글` では Backspace が `한그`→`한ㄱ`→`한` と字母単位で戻る。さらに Backspace すると確定済み prefix の `한` は音節単位で消える。これは Terminal 固有ではなく、確定済み prefix をセッションが持たない現在の共通設計である。

## vm4 の失敗の原因

vm4 の手順どおり、证据取得のために Terminal の全選択コピー（Ctrl+Shift+A/C）を実行して選択を残したまま Backspace を押すと、`gks`→`한` が1回で空になる。IME の Backspace 処理ではなく、Terminal に残った選択範囲をホスト側が削除した結果である。したがって vm4 の「`gks`→`한`; Backspace 1回で空」はテスト手順起因で、TIP の修正は不要だった。

## 他の失敗との関係

同じ原因ではない。

- 予測: クリーンな入力行でも `dlTtmqsl`→`있습니` で候補が出ない（base 53b2d6ae3）。
- 漢字: base でも `gkrry`→`학교` の後 VK_HANJA で候補ウィンドウが出る。vm4 の失敗は版ずれまたは手順差の可能性が高い。
- respace: クリーンな入力行で `학교에갑니다` の後 Ctrl+Shift+Space を押しても候補が出ない。Backspace とは別原因。

## 追加した回帰テスト

`KoreanTsfTest.BackspaceEditsCurrentSyllableByJamo` は、通常の TSF composition で `한`→`하`→`ㅎ`→空を確認する。
