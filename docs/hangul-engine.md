# ハングル合成エンジン（src/hangul）

mozc-ko 独自のハングル合成エンジンの設計、データ形式、条件言語、配列の追加方法をまとめる。エンジンは Mozc の日本語エンジンに依存しない独立ライブラリで、absl と protobuf だけを使う（テストは gtest）。Mozc の composer・session への接続はまだ行っていない。

GPL/LGPL のプロジェクトや 날개셋 のコードは使っていない。参照したのは公開資料にある挙動と考え方だけ。

## ビルドとテスト

```sh
cd src
bazelisk test //hangul:all
```

| ターゲット | 内容 |
|---|---|
| `//hangul:jamo` | Unicode 層。役割判定、現代音節の算術合成・分解、互換字母との対応、字母表記の解析、UTF-8 |
| `//hangul:condition` | 条件言語 |
| `//hangul:layout` | 配列データの読込・検証。組込み配列を埋め込む |
| `//hangul:engine` | 合成エンジン |
| `//hangul:test_case_runner` | 配列ファイル内のテストケースを実行する。ユーザー配列の検査にも使える |
| `*_test` | gtest。`engine_test` が配列ファイルのケース、全音節、ランダム打鍵を実行する |

## 全体の構成

処理は3層に分かれ、どの層もデータで定義する。

1. **配列（key）**: キー → 役割付き字母、または文字列。
2. **合成規則（combine / split / options）**: 同じ役割内の字母結合（ㄱ＋ㅅ→ㄳ、ㅗ＋ㅏ→ㅘ、ㄱ＋ㄱ→ㄲ）、終声の次音節への移動（도깨비불）、一打の複合終声の分割、順序補正（모아치기）。
3. **条件言語（when）**: 表だけでは書けない状態依存の動作。キーの解釈（갈마들이）と結合規則の適用条件に使う。

C++ 側のオートマトンは小さな固定部分だけで、配列ごとの違いはすべてデータにある。

### 状態

合成中の音節は1つだけで、L（初声）・V（中声）・T（終声）の3スロットを持つ。各スロットは入力された字母の列（part）を持ち、part ごとに「その字母を入れた後のスロット値」と、その字母が終声として次音節へ移るときの初声形を記録する。スロット値は任意の結合字母（コードポイント）なので、옛한글 の字母も再設計なしで扱える。

```
Part { jamo, value_after, initial, seq }
Slot { parts[] }       値 = 最後の part の value_after
Syllable { L, V, T }   last = 最も新しい part のスロット
```

例: 두벌식 `e k f r` の後は L=[ㄷ] V=[ㅏ] T=[ㄹ→ㄹ, ㄱ→ㄺ]。母音が来ると T の最後の part（ㄱ）を外して T=ㄹ に戻し、ㄱ を次音節の初声にする。表示文字列から逆算はしない。

### 1打鍵の処理

1. キーを引き、`case` を上から評価して最初に成立したものを使う。該当なし・未定義キーは、合成中の音節を確定してキーを素通し（`consumed=false`）。文字列ならば、確定してからその文字列も確定する。
2. 役割固定の字母（L/V/T）は `TryPlace`:
   - スロットが埋まっていれば、直前の字母が同じスロットのときだけ結合表を引く（ㄹ,ㄱ→ㄺ。ㄹ,ㅏ,ㄱ は結合しない）。
   - 空なら、`STRICT` では後ろの役割（V に対する T など）が空のときだけ入る。`FILL`（모아치기）では常に入る。
3. 入らなければ、V かつ `move_final` なら終声移動を試す（下記）。それもだめなら現音節を確定して新しい音節を始める。
4. 共用子音（`C`）は、音節に L と V があれば T として、それ以外は L として試す。だめなら確定して新しい音節の L（L 形がなければ T）にする。

**終声移動（도깨비불）**: T の最後の part が初声形を持つ（`C` キーで入った）ならそれを外して次音節の L にする。持たない場合、その part が単独で `split` 規則があれば `keep` を残して `move` を移す。どちらもなければ移動しない。このため、Shift 一打の ㄲ は丸ごと移り、二打の ㄺ は ㄱ だけが移り、세벌식 の固定終声は移らない。

### Backspace と履歴

打鍵ごとに直前の音節状態を積む（`history_`）。Backspace は1つ戻すだけなので、結合・移動・順序補正の後でも正確に直前へ戻る。確定を伴った打鍵の後は、新しい音節の履歴を「新しい part から1つずつ外した状態」の列として作り直す（`닭＋ㅏ → 달｜가` の後の Backspace は `ㄱ`、もう一度で空）。確定済みの文字には触れない。合成中でなければ Backspace は `consumed=false` を返す。

### 出力

| 音節の状態 | 出力 |
|---|---|
| 現代の L＋V（＋T） | 完成形（U+AC00–D7A3、算術合成） |
| 現代の字母1つだけ | 互換字母（ㄱ U+3131 など）。`isolated_jamo: CONJOINING` なら下の形 |
| それ以外（旧字母、L＋T、V＋T など） | 結合字母。欠けた L は U+115F、欠けた V は U+1160 で補う（L＋Vf、Lf＋V、Lf＋Vf＋T、L＋Vf＋T） |

U+11A7 を「終声なし」として出すことはない。preedit と確定は同じ規則で作る。

### API

```cpp
auto layout = mozc::hangul::LoadBuiltinLayout("dubeolsik");  // StatusOr
mozc::hangul::Engine engine(*layout);
Result r = engine.ProcessKey(U'r');   // {commit, preedit, consumed}
r = engine.Backspace();
r = engine.DeleteSyllable();          // 音節単位の削除（Gulja 相当）
r = engine.Flush();                   // 確定
engine.Reset();                       // 破棄
```

- `commit`: 文書に挿入する文字列（UTF-8）。preedit より前に入れる。
- `preedit`: このイベント後の preedit 全体。前回の preedit を置き換える。
- `consumed=false`: エンジンはキーを使わなかった。ホストは `commit` を入れた後、キーを自分で処理する（文字の入力、1文字削除など）。

キーは「US QWERTY でそのキーが出す文字」（Shift 込み）で渡す。仮想キーコードや Caps Lock の扱いはホスト側の変換層の役目。

## データ形式

配列は `src/hangul/layout.proto` の `Layout` メッセージを protobuf テキスト形式で書く。新しいパーサーは作らず、Mozc がすでに持つ protobuf の TextFormat を使う。

```textproto
id: "dubeolsik"                # base から参照される ID
name: "두벌식 (KS X 5002)"
base: "..."                    # 任意。継承元の ID

options {
  order: STRICT                # STRICT | FILL（모아치기）
  move_final: true             # 도깨비불
  isolated_jamo: COMPAT        # COMPAT | CONJOINING
}

key { key: "r" jamo: "Cㄱ" }   # 共用子音
key { key: "k" jamo: "Vㅏ" }
key { key: "T" text: ";" }     # 文字列（先に合成を確定してから確定）
key { key: "/"                 # 条件付き（갈마들이）
      case { when: "L && !V" jamo: "Vㅗ" }
      case { jamo: "Lㅋ" } }

combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" }
combine { a: "Vㅡ" b: "Vㅣ" result: "Vㅢ" when: "L == ㅇ" }
split { jamo: "Tㄺ" keep: "Tㄹ" move: "Lㄱ" }

test { name: "도깨비불"
       keys: "e k f r k"
       expect: "–｜ㄷ → –｜다 → –｜달 → –｜닭 → 달｜가" }
```

### 字母の表記

| 表記 | 意味 |
|---|---|
| `Lㄱ` `Vㅘ` `Tㄳ` | 役割固定の字母。役割文字の後は互換字母、結合字母そのもの、`U+XXXX` のいずれか |
| `LU+1140` `VU+119E` | 旧字母はコードポイントで書く（ㅿ、ㆍ） |
| `Cㄱ` | 共用子音。エンジンが状態から L か T を選ぶ。L 形・T 形の片方がなくてもよい（`Cㄸ` は T 形なし） |

役割は Unicode の Hangul_Syllable_Type の範囲で検証する（L: U+1100–115E, A960–A97C、V: U+1161–11A7, D7B0–D7C6、T: U+11A8–11FF, D7CB–D7FB）。

### 要素

| 要素 | 内容 |
|---|---|
| `key` | `key` は1文字。`jamo` / `text` / `case` のどれか1つ。`case` は上から評価し、`when` のない case は最後にだけ置ける |
| `combine` | 同じスロットで a の直後に b が来たら result。**a・b・result は同じ役割でなければ読込エラー**（L＋L→T のような役割変換で字母が重複・欠落するのを防ぐ）。同じ組に複数書くときは `when` 付きを先に、`when` なしを最後に |
| `split` | 一打で入った複合終声を移動時に分ける。jamo と keep は T、move は L |
| `options` | 上記3項目。未指定は STRICT / false / COMPAT |
| `test` | キー列と各打鍵後の期待値 |

### 継承

`base` を書くと、継承元を先に適用し、その上にこのファイルを重ねる。同じキー、同じ結合の組、同じ split はこのファイルの定義で置き換わり、`options` は書いた項目だけ上書きする。継承元のテストは継承先では実行しない（継承元で実行される）。参照ループと16段を超える継承は読込エラー。

```textproto
id: "dubeolsik-yeonta"
base: "dubeolsik"
combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄲ" }   # 連打で濃音
combine { a: "Tㄱ" b: "Tㄱ" result: "Tㄲ" }
```

### 読込時の検査

構文エラー（行・列つき）、未知のフィールド、2文字以上のキー、同一ファイル内のキーや split の重複、到達できない case・結合規則、役割の不一致、未知の base、継承ループ、条件式の構文エラーをすべて読込時にエラーにする。エラーにはどの要素かが入る。

## テストケースの書式

`test.keys` は空白区切りのキー列。特殊キーは `Space`、`BS`（`Backspace`）、`Flush`、`Reset`、`DelSyl`。

`test.expect` は各打鍵後の `確定追加｜preedit` を `→` で区切ったもの（research/hangul-input.md の表と同じ書式）。

| 記号 | 意味 |
|---|---|
| `–`（U+2013） | 空 |
| `␠`（U+2420） | 空白 |
| `{Lㅎ,Tㄴ}` | 役割ごとの未完成音節。フィラーを補った結合字母に展開する（例 U+1112 U+1160 U+11AB） |
| `｜`（U+FF5C） | 確定と preedit の区切り |

エンジンが使わなかった印字キー（`consumed=false`）は、ホストが挿入する分としてその打鍵の確定に追加して比べる。例えば `r k s k Space` の最後は `나␠｜–`。

失敗すると期待値と実際の値を同じ書式で並べて表示する。`RunLayoutTests()` はライブラリ側にあるので、ユーザー配列を読み込む UI からも同じ検査を実行できる。

## 条件言語

キーの `case.when` と `combine.when` に書く、現在の音節に対する真偽式。変数・代入・ループ・算術を持たないので停止が保証され、評価は式の長さに比例する。式の長さは1000バイトまで。

```
expr    := or
or      := and ("||" and)*
and     := not ("&&" not)*
not     := "!" not | primary
primary := "(" expr ")" | "true" | "false"
         | SLOT                       スロットが埋まっている
         | SLOT ("==" | "!=") JAMO    スロットの値（結合後）
         | SLOT ("==" | "!=") "none"
         | "last" ("==" | "!=") (SLOT | "none")   最後に入った字母のスロット
SLOT    := "L" | "V" | "T"
JAMO    := 互換字母（ㅗ）、結合字母、U+XXXX。役割は左辺のスロットから決まる
```

例:

| 式 | 意味 |
|---|---|
| `L && !V` | 初声だけがある（신세벌식 の「初声の直後は母音」） |
| `last == V && V == ㅗ` | 直前に ㅗ を打った（ㅘ を作る右側の ㅏ） |
| `V && !T` | 母音まであり終声が空 |
| `!L && !V && !T` | 空の状態 |

`testdata/condition_demo.textproto` に、P2 の記述にある `k / f → 과` と `k f c j f → 각아` を条件言語で再現した例がある（P2 そのものではない）。

## 組込み配列

| ID | ファイル | 内容 |
|---|---|---|
| `dubeolsik` | `layouts/dubeolsik.textproto` | 두벌식 KS X 5002。26字＋Shift 7字（ㅃ ㅉ ㄸ ㄲ ㅆ ㅒ ㅖ）。連打による濃音は無効（libhangul 既定と同じ）。数字・記号は素通し |
| `sebeolsik-390` | `layouts/sebeolsik_390.textproto` | 세벌식 390。全キー（記号含む）。STRICT、終声移動なし |
| `sebeolsik-final` | `layouts/sebeolsik_final.textproto` | 세벌식 최종（3-91）。27終声すべて直接入力可。記号配置も含む |

テスト用の配列（`testdata/`）: `dubeolsik-yeonta`（連打 on）、`sebeolsik-390-moa`（모아치기）、`old-hangul-demo`（아래아 で旧字母スロットを確認）、`condition-demo`。

390・최종 の記号キーは、research ノートの字母表（libhangul の XML から整理されたもの）と OHI の配列表を照合して書いた。US QWERTY と同じ文字を出すキーは書かずに素通しにしている。

## 配列の追加方法

1. `src/hangul/layouts/<名前>.textproto` を作る。既存配列の変種なら `base` で継承し、違う部分だけ書く。
2. `test` に代表的な打鍵列と期待値を書く。資料の表があればそのまま写せる書式にしてある。
3. 組込みにする場合は `src/hangul/BUILD.bazel` の `mozc_embed_file` の一覧と、`layout.cc` の `#include` と `kBuiltins` に1行ずつ足す。
4. `bazelisk test //hangul:all` を実行する。`engine_test` が配列ファイルのケース、全11,172音節の入力可否、ランダム打鍵（クラッシュ、不正な Unicode、Backspace で空に戻るか）を新しい配列にも自動で適用する。

組込みにしない配列は、実行時に `LoadLayout(text)` で読み込める（`base` には組込み配列の ID、または独自の `LayoutResolver` で解決する ID を使える）。

## テストの内容

| 種類 | 内容 |
|---|---|
| 配列ファイルのケース | 7ファイル計67件。hangul-input.md の打鍵例のうち 두벌식・390・최종 に当てはまるものすべてと、Backspace、順序補正の全6順列、確定文字、記号キーなど |
| 配列表の照合 | 두벌식 26キー×Shift 両層、390・최종 の L/V/T キー表を research ノートの表と突き合わせる（配列ファイルとは独立に C++ 側に書いた表） |
| 再音節化 | 単純終声14種と一打 ㄲ・ㅆ の移動、겹받침 11種で前成分が残ること、ㄸ・ㅃ・ㅉ が終声にならないこと |
| 全音節 | 3配列それぞれで 11,172 音節すべてを打鍵で組み立て、preedit・確定・Backspace で空に戻るまでの段数を検査 |
| 算術 | 11,172 音節の合成・分解の往復、範囲外の拒否、互換字母の対応 |
| ランダム打鍵 | 全7配列 × 3,000 列（最大40打、未定義キー・Backspace・Flush・音節削除を混ぜる）。不正な UTF-8 や想定外の文字がないこと、preedit が3字以内、最後に Backspace を繰り返すと必ず空に戻り確定文字に触れないこと |
| 読込検査 | 各種エラー、継承、継承ループ |

## 今回やっていないこと

- Mozc の composer・session・TSF への接続（次のタスク）。
- 옛한글 配列（状態と出力は対応済み。`old-hangul-demo` で確認）。KS X 1026-1 形式で出せない列の報告、방점。
- キーの自動リピート（長押し）と連打の区別。API にリピートフラグがない。
- 同時打鍵（時間窓）、確定済み音節の再編集、役割の差し替え（날개셋 の「지금 글자의 성분을 계속 고치기」相当）。
- 結合表の共有（`include`）。今は各配列ファイルに結合表を書いている（継承で共有はできる）。
- preedit と確定で別の出力形式を選ぶ設定。
- 순아래・신세벌식 P2 など他の配列。
