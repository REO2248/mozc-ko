# 韓国語の語節内形態素解析

M5 の単体試作。UTF-8 の語節一つに対して、語彙形、POS、原文上の半開バイト範囲、漢字語名詞フラグを返す。例えばテスト辞書の `학교에서` は `학교/NNG` の範囲 `[0, 6)` と `에서/JKB` の範囲 `[6, 12)` に分かれ、前者だけが漢字語になる。漢字表記と語義の選択は将来の候補生成の役割とする。

## 注釈

[注釈](corpus/annotations.txt)は既存の [CC0 原文](../ko_predict/corpus/cc0/authored/README.md)の全34ドメインにまたがる。先頭の2～3行を文脈ごとに読み、手で語彙形、品詞、漢字語を付けた。ドメイン34の3行目は学習側。全文の完全重複をビルド時に拒否し、各ドメインで1文を評価側に固定した。原文の行を単位に分けるため、同じ語節や語幹が両側に出ることがある。81行・847語節のうち、499語節が学習用、348語節が評価用。目標1万語節まで9,153語節が残る。[CC0 NOTICE](corpus/NOTICE)

| 表記 | 意味 |
| --- | --- |
| `05 1 train \| ...` | 2桁のドメイン番号、原文の1始まりの行番号、用途。右辺は空白区切りで原文の各語節に対応。 |
| `학교!,에서:JKB` | コンマで表層を区切る。無指定の品詞は `NNG`。`!` は文脈上で漢字語と判断した名詞にのみ付ける。 |
| `걸어=걷:VV+어:EC` | 左辺が表層、右辺が展開順の語幹・語尾。ㄷ・ㅂ・르不規則、`하다` の縮約、融合終声などをこの形式で持つ。 |
| `책,을:JKO` と `학교!,를:JKO` | 助詞と語尾は実際に観測した異形態と品詞を記録する。 |
| `\u002C:SP` | 記法に使う文字のエスケープ。符号位置を4桁の16進数で書く。 |

語彙化した複合語を一単位にし、透明な派生の一部を語根＋接辞で保持する。原文の句読点も語節内で分ける。漢字語フラグの対象は、文脈上で漢字語と判断した名詞のうち、他の形態素と重ならず原文の範囲が取れるもの。混種の複合語全体や語根タグにフラグは付けない。同じ語節のすべての形態素を展開しても、融合群がラティス上で消費する表層範囲は一つである。

初回のラベルを隠した同一注釈者の二回目は、ドメインごとに約1割、合計85語節をハッシュ順で抽出した。[二回目の記録](corpus/review.txt)との比較では、形態素列・表層群・フラグが完全一致したのは83/85（97.65%）、漢字語範囲が一致したのは85/85（うち漢字語を含む21/21）。差は `같은` の表層群と `적으세요` の敬語語尾の分解。評価には初回のラベルを使い、この値は注釈者内の一致率として扱う。

## POS と接続データ

[POS 定義](pos.def)の並び順を0始まりで `lid` と `rid` に共用する。世宗系42 IDで、0は Mozc と同じ BOS/EOS、41は実行時の未知語。各行の第2引数を平滑化の粗クラスに使う。

| ID | タグ | 内容 |
| --- | --- | --- |
| 0 | Boundary | 語節開始／終了 |
| 1–5 | NNG, NNP, NNB, NP, NR | 普通／固有／依存名詞、代名詞、数詞 |
| 6–10 | VV, VA, VX, VCP, VCN | 動詞、形容詞、補助用言、肯定／否定指定詞 |
| 11–14 | MM, MAG, MAJ, IC | 冠形詞、一般／接続副詞、感動詞 |
| 15–23 | JKS, JKC, JKG, JKO, JKB, JKV, JKQ, JX, JC | 主格、補格、属格、目的格、副詞格、呼格、引用格、補助、接続助詞 |
| 24–28 | EP, EF, EC, ETN, ETM | 先語末、終結、接続、名詞化、連体形語尾 |
| 29–34 | XPN, XSN, XSV, XSA, XSM, XR | 接頭辞、名詞／動詞／形容詞／副詞を作る接尾辞、語根。XSM は拡張タグ |
| 35–37 | SF, SP, SY | 文末、区切り、その他の記号 |
| 38–40 | SL, SH, SN | 外国文字、漢字表記、数字 |
| 41 | UNK | 未知語。元の表層を保持 |

接続行列は学習分の語節内 bigram を数え、行を直前の `rid`、列を次の `lid` とする。粗い遷移先のクラスに加算1の平滑化を施し、クラス内のタグへ均等に配分した確率を、細かいタグに対する強さ5の事前分布に使う。コストは `round(-100 * log(P))`。辞書の語彙コストは最初のタグごとの頻度に0.5を足した値から算出する。融合群の内部接続を語彙コストに足すのは一度だけ。語節間の遷移はモデルの範囲外。

`--export-mozc` は `id.def`、`connection.def`、`dictionary.tsv` を出力する。行列は Mozc の [gen_connection_data.py](../data_manager/gen_connection_data.py) が受け取る密なテキスト形式。辞書は `key, lid, rid, cost, value` の5列をタブで区切り、表層をキーと値に使う。同じ表層の最小語彙コストの行を出力する。複数の解析や展開、漢字語フラグには次の KMO1 を使う。韓国語向けの Mozc `PosMatcher` と `UserPos` を含むデータセットの生成は別工程。

## KMO1 と実行時

リトルエンディアン。ヘッダーは `KMO1` の4バイト、POS数 `u16`、エントリ数 `u32`。続いて行優先の `u16` 接続行列、辞書エントリが並ぶ。辞書エントリは `key_bytes:u8, lid:u8, rid:u8, cost:u16, key, part_count:u8` と、各形態素の `lemma_bytes:u8, pos:u8, hanja:u8, lemma` を持つ。タグを追加・並べ替える場合は形式版も更新する。入力上限は正規化済み UTF-8 の255バイト。

C++ は Unicode 境界の対ごとに辞書キーを検索し、直前の `rid` ごとに最小コストの経路を保持して EOS から逆走する。未知の接頭部または語節全体に `UNK` の辺を置く。前の文字が現代ハングル音節なら `이/가`、`을/를`、`은/는`、`으로/로` の終声条件を確認する。最後の組には ㄹ 終声の例外を含める。未知の活用を展開する生産的な規則や漢字語生成は今後の作業。融合で原文範囲を共有する形態素には漢字語フラグを出さない。

## 再現

Windows では [ビルド手順](../../docs/build-windows-ko.md)に従い Anaconda を PATH から除外し、`BAZEL_LLVM` に LLVM の既存パスを指定する。Bazel は `src` で実行する。データを取り出す場合は `//ko_morph:data` がモデルと NOTICE を参照する。

```sh
bazelisk test --config release_build //ko_morph:segmenter_test //ko_morph:build_model_test
bazelisk build --config release_build //ko_morph:data //ko_morph:segmenter_eval
```

以下はリポジトリルートで原文照合、二回目の一致率、評価を再現するコマンド。Kiwi を比較する場合はローカルの隔離環境に `kiwipiepy` を用意し、評価コマンドに `--kiwi` を付ける。`segmenter_eval.exe` は Windows の実行ファイル名。

```sh
python src/ko_morph/build_model.py --annotations src/ko_morph/corpus/annotations.txt --pos src/ko_morph/pos.def --corpus src/ko_predict/corpus/cc0/authored/domains --output morph.bin --export-mozc mozc-morph-data
python src/ko_morph/review_annotations.py --annotations src/ko_morph/corpus/annotations.txt --pos src/ko_morph/pos.def --review src/ko_morph/corpus/review.txt
python src/ko_morph/evaluate.py --annotations src/ko_morph/corpus/annotations.txt --pos src/ko_morph/pos.def --model morph.bin --program src/bazel-bin/ko_morph/segmenter_eval.exe
```

## 初回評価

評価は348語節・正解734形態素。形態素 F1 は語節内の `(語彙形, POS)` の最長共通部分列を真陽性としてマイクロ集計する。漢字語範囲の完全一致は原文のバイト範囲集合で判定し、正解の漢字語を含む83語節での完全一致と、正例の範囲 F1 も集計した。Kiwi 0.25.1（モデル0.25.0）には学習分に現れた漢字語名詞だけを照合し、Kiwi が返す原文範囲と語彙形が一致する場合にフラグを付けた。

| 解析器 | 形態素 F1 | 漢字語範囲の完全一致 | 漢字語ありの完全一致 | 範囲 F1 | p95/語節 | モデルのディスク容量 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| KMO1 | 28.55% | 273/348（78.45%） | 8/83 | 17.58% | 2.00 µs | 13,919 B |
| Kiwi＋学習済み漢字語照合 | 83.25% | 275/348（79.02%） | 11/83 | 22.92% | 150.10 µs | 109,230,387 B |

Windows x64、Intel Core Ultra 7 265KF。C++ は最適化ビルド。両方とも一周のウォームアップ後、1語節ずつ40周（13,920呼び出し）。初回ロード、入出力、スコア集計は計時外。Kiwi は Python API の呼び出しを含み、漢字語照合は計時外。Kiwi の容量はローカルに展開したモデルパッケージ。KMO1 は42×42行列と492解析（463表層キー）を含み、256/348語節が未知語を含んだ。
