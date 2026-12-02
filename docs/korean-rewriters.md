# 韓国語 rewriter の候補生成 API

`src/ko_rewriter` の公開関数は `mozc::ko_rewriter` 名前空間にある。
呼び出し側は明示操作で選ばれた入力範囲を渡し、利用者が候補を選んだときに置換する。
韓国語の入出力は UTF-8。候補が作れない場合は `std::nullopt` または空の配列を返す。

## 数詞とウォン

`//ko_rewriter:number` の `ReadSinoNumber` は 4 桁ごとに 만・억・조・경 を付け、
非ゼロのブロックを空白で区切る。例えば `1234567890` は
`십이억 삼천사백오십육만 칠천팔백구십`、`3.05` は `삼점영오` になる。
`GroupDigits` は符号と元の桁を保って 3 桁ごとにコンマを入れる。
`ReadDigits` は先頭のゼロも含めて一桁ずつ読む。数値 API は 128 バイトまでの
ASCII トークンを受け付け、数量読みの整数部は先頭ゼロを除いて 20 桁まで。

`ReadNativeNumber` は 1〜99 の独立形と助数詞前の形を返す。
`ReadCounter` は `Counter` で意味を指定し、`3개` は `세 개`、
回数の `3번` は `세 번`、番号の `3번` は `삼 번` になる。
固有数詞を選ぶ助数詞でも 0 や 100 以上には漢数詞を使う。
`FormatWon("15000")` は `15,000원`、`₩15,000`、`만 오천 원`、
金額欄向けの `일만오천원` を返す。符号付きの通貨記号表記は `-₩10,011` のように
符号を先頭に置く。接尾辞の認識と ID・電話番号の扱いは呼び出し側で行う。

## 日付と時刻

`//ko_rewriter:date_time` の `DateCandidates` と `TimeCandidates` は、
グレゴリオ暦の日付と 24 時間制の時刻を受け取る。
`DateTimeCandidates` は ASCII の `YYYY-MM-DD` と `HH:MM` を読み取る。
日付は `2026년 12월 2일`、`2026. 12. 2.`、`2026-12-02`、`12월 2일 (수)` の順で返す。
時刻は `오후 3:05`、`15:05`、`오후 3시 5분`、`오후 세 시 오 분` の順で返す。
`RelativeDateTimeCandidates` は渡されたローカル日時から `어제`、`오늘`、`내일`、
`지금` を解決する。候補一覧を開いた時点の日付と時刻を渡せば同じ基準で候補を作れる。

## 単位

`//ko_rewriter:unit` の `FormatMeasurement` は数値と許可表の単位を読み取り、
`12km` から `12 km` と `12킬로미터`、`20℃` から `20 °C` と `섭씨 20도` を返す。
符号、小数部、ゼロを含む数値部分はそのまま使う。SI 記号は大文字と小文字を区別する。
`㎡`、`㎖`、`평`、`인치` なども受け付ける。

## 絵文字と顔文字

`//ko_rewriter:emoji` の `LookupEmoji` は検索語を NFC に正規化し、韓国語の短名とキーワードを完全一致で検索する。
`EmojiMatch::kIncludePrefix` を指定すると完全一致の後に前方一致を追加する。
結果は重複なしで既定 32 件、最大 64 件。値と短名のビューは静的に保持される。
`LookupEmoticons` も検索語を NFC に正規化し、自作の顔文字 6 件を短名で検索する。
`표정` と `얼굴문자` では一覧を返す。正規化表は Unicode 17.0.0 の UCD から
`generate_nfc.py` で抽出した。[Unicode Character Database](https://www.unicode.org/Public/17.0.0/ucd/)

CLDR 48 の `annotations/ko.xml` と `annotationsDerived/ko.xml` から
Unicode Emoji 17.0 の fully-qualified 列に対応する韓国語の短名とキーワードを抽出した。
`src/ko_rewriter/data/emoji-ko-48.tsv` を Bazel で索引化する。ビルド時は同梱の TSV を使う。
データを更新するときは、公式配布のアーカイブと絵文字一覧を用意して
`generate_emoji.py refresh --cldr-archive … --emoji-test … --output … --notice …` を実行する。
索引を含む成果物を配布するときは、出典の著作権表示を含む
[Unicode-3.0 の告知](../src/ko_rewriter/data/LICENSE.unicode)を配布物の文書に収録する。
[CLDR 48 配布元](https://unicode.org/Public/cldr/48/)・[Emoji 17.0 配布元](https://www.unicode.org/Public/17.0.0/emoji/emoji-test.txt)

## 두벌식 の入力モード修復

`//ko_rewriter:mode_repair` の `QwertyToHangul("dkssud")` は `안녕`、
`HangulToQwerty("ㅗ디ㅣㅐ")` は `hello` を返す。
英字は Shift を区別し、`src/hangul` の既定の 두벌식 設定で合成する。
`rt` は `ㄳ`、`rtk` は `ㄱ사` になる。逆方向は現代ハングル音節・結合字母・互換字母を
標準キー列へ展開する。句読点や絵文字は保持する。Shift で字母が変化しないキーは、
逆方向では小文字に正規化される。操作方向と対象範囲は呼び出し側が指定する。
どちらの関数も 256 バイトを超える入力は原文を返す。

## 検証と後続作業

`src` で `bazelisk test --config release_build //ko_rewriter:tests` を実行する。
Windows のツールチェーンは [Windows ビルド手順](build-windows-ko.md) に従う。
候補ウィンドウと TSF への接続、
単位換算、電卓、子音＋한자 の記号表は後続作業とする。
