# vm4 Chrome 予測候補の切り分け

## 結論

Chrome では合成中の範囲について input scope の遷移を列挙できず、予測候補の非同期表示時の範囲検証で候補が取り消されていた。キー到達・予測モデル・レンダラー自体は動いていた。

修正では、scope 情報が本当に存在しない場合と、遷移があって検証できない場合を分ける。scope 情報が無い store は制限なしとして扱い、明示された `IS_PRIVATE` / password 系 scope や検証できない遷移は従来どおり拒否する。

## 予測候補が出る条件

- mozc-ko が開いていて、フォーカス中の編集可能な TSF context で入力している。
- read-only ではなく、password/private scope ではない。
- シークレットモードではなく、history learning level が `DEFAULT_HISTORY`。
- 設定ファイルの監視・読み込みが完了し、韓国語設定が適用済み。
- `completion` / `next_word` が有効（既定は両方 true）。
- 物理キーまたは Backspace が IME に消費され、非同期候補の生成までフォーカス・カーソルが変わらない。
- 単語は最大 64 音節（UTF-8 で 192 バイト）。completion は合成中の prefix、next word は Space で確定した直後の単語を使う。
- モデルは `korean_prediction_model.inc` として DLL に埋め込まれ、外部モデルファイルは不要。completion/next word/learning のいずれかが有効なときに初期化される。
- ユーザー辞書・埋め込み予測モデルに prefix に対応する候補があること。

## 実機確認

Chrome の通常 input で `dlTtmqsl` を入力すると preedit は `있습니` になり、`MozcKoCandidateWindow` が表示された。Tab で `있습니다` に置き換わることを確認した。
