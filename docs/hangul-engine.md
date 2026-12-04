# ハングル合成エンジン（src/hangul）

mozc-ko 独自のハングル合成エンジンの設計、データ形式、挙動スイッチ、条件言語、配列の追加方法をまとめる。エンジンの依存は absl と protobuf（テストは gtest）。Windows の TSF は、各入力コンテキストに `session/korean_session` を作り、このエンジンで入力を処理する。配列の設定は [Windows 版のインストール](install-ko.md) を参照。

GPL/LGPL のプロジェクトや 날개셋 のコードは使っていない。参照したのは公開資料にある挙動と考え方だけ（libhangul はヘッダーと文書でオプションの種類と既定値を確認しただけ）。

## ビルドとテスト

```sh
cd src
bazelisk test //hangul:all
```

| ターゲット | 内容 |
|---|---|
| `//hangul:jamo` | Unicode 層。役割判定、現代音節の算術合成・分解、互換字母との対応、字母表記の解析、UTF-8 |
| `//hangul:keycode` | 物理キー名（KeyboardEvent.code）、修飾キー、Windows スキャンコードからの変換、テスト用の US QWERTY 表記 |
| `//hangul:condition` | 条件言語 |
| `//hangul:layout` | キーマップとオートマトンの読込・検証。組込みデータを埋め込む |
| `//hangul:engine` | 合成エンジン |
| `//hangul:test_case_runner` | データファイル内のテストケースを実行する。ユーザーのファイルの検査にも使える |
| `*_test` | gtest。`engine_test` がデータファイルのケース、全音節、ランダム打鍵を実行する |

## 全体の構成

入力方式は次の3つを重ねたもの。

```
入力方式 = キーマップ（物理キー → 字母・記号）
         + オートマトン（字母をどう音節に組むか、スイッチの既定値）
         + ユーザー設定（スイッチの上書き）
```

| 種類 | 置き場所 | 持つもの |
|---|---|---|
| キーマップ `Keymap` | `src/hangul/data/keymap_*.textproto` | 物理キー（＋修飾キー）→ 役割付き字母・文字列、状態で変わるキーの割当（`case` と条件式、갈마들이）、使うオートマトンの ID、テスト |
| オートマトン `Automaton` | `src/hangul/data/automaton_*.textproto` | 字母の結合表（ㄱ＋ㅅ→ㄳ、ㅗ＋ㅏ→ㅘ、ㄱ＋ㄱ→ㄲ）、一打の複合終声の分割、条件付き結合、挙動スイッチの既定値（도깨비불、모아치기 など）、テスト |
| ユーザー設定 `Options` | 実行時に `Engine` へ渡す | オートマトンの既定値のうち変えたいスイッチだけ |

390 と 최종 は同じ `sebeolsik` オートマトンを使い、두벌식 系のキーマップは `dubeolsik` オートマトンを使う。キーマップとオートマトンはそれぞれ `base` で継承できる。キーマップが指定するのとは別のオートマトンを組み合わせることもできる（`LoadBuiltinLayout("dubeolsik", "sebeolsik")`、テストの `automaton:`）。

C++ 側のオートマトン処理は小さな固定部分だけで、配列ごとの違いはすべてデータにある。

### 状態

合成中の音節は1つだけで、L（初声）・V（中声）・T（終声）の3スロットを持つ。各スロットは入力された字母の列（part）を持ち、part ごとに「その字母を入れた後のスロット値」と、同じキーのもう一方の役割の字母（終声なら次音節へ移るときの初声形、初声なら終声形）を記録する。スロット値は任意の結合字母（コードポイント）なので、옛한글 の字母も再設計なしで扱える。

```
Part { jamo, value_after, alt, seq, origin }
Slot { parts[] }       値 = 最後の part の value_after
Syllable { L, V, T, tone_mark }   last = 最も新しい part のスロット
```

例: 두벌식 `e k f r` の後は L=[ㄷ] V=[ㅏ] T=[ㄹ→ㄹ, ㄱ→ㄺ]。母音が来ると T の最後の part（ㄱ）を外して T=ㄹ に戻し、ㄱ を次音節の初声にする。表示文字列から逆算はしない。

### 1打鍵の処理

1. 物理キーと修飾キーでキーマップを引き、`case` を上から評価して最初に成立したものを使う。該当なし・未定義キーは、合成中の音節を確定してキーを素通し（`consumed=false`）。文字列は合成中の音節に続けて確定する。U+302E または U+302F 1字を返す割当は音節末尾の傍点として扱う。
2. 役割固定の字母（L/V/T）は `TryPlace`:
   - スロットが埋まっていれば、直前の字母が同じスロットのときだけ結合表を引く（ㄹ,ㄱ→ㄺ。ㄹ,ㅏ,ㄱ は結合しない）。スイッチで無効になっている規則は使わない。
   - 空なら、`STRICT` では後ろの役割（V に対する T など）が空のときだけ入る。`FILL`（모아치기）では常に入る。
3. 入らなければ、V かつ `move_final` なら終声移動を試す（下記）。それもだめなら現音節を確定して新しい音節を始める。
4. 共用子音（`C`）は、音節に L と V があれば T として（`lone_vowel_takes_final` なら V だけでも T）、それ以外は L として試す（`FILL` なら V だけの音節にも L として入る）。だめなら `non_choseong_combine` を試し、それもだめなら確定して新しい音節の L（L 形がなければ T）にする。

**終声移動（도깨비불）**: T の最後の part が初声形を持つ（`C` キーで入った）ならそれを外して次音節の L にする。持たない場合、その part が単独で `split` 規則があれば `keep` を残して `move` を移す。どちらもなければ移動しない。このため、Shift 一打の ㄲ は丸ごと移り、二打の ㄺ は ㄱ だけが移り、세벌식 の固定終声は移らない。

### Backspace と履歴

打鍵ごとに直前の音節状態を積む（`history_`）。Backspace は1つ戻すだけなので、結合・移動・順序補正の後でも正確に直前へ戻る。確定を伴った打鍵の後は、新しい音節の履歴を「新しい part から1つずつ外した状態」の列として作り直す（`닭＋ㅏ → 달｜가` の後の Backspace は `ㄱ`、もう一度で空）。確定済みの文字には触れない。合成中でなければ Backspace は `consumed=false` を返す。`backspace_by_syllable` では音節全体を消す。

1音節に保持できる打鍵履歴は、字母と傍点を合わせて32打まで。上限に達した音節に次の字母を入れるときは、先にその音節を確定して新しい音節を始める。次の打鍵が傍点なら、その傍点を音節に付けてから確定する。キーの条件は打鍵直前の状態に対して評価する。順序番号は現在の音節内だけで使い、履歴とともに上限を持つ。

傍点は実字母の中声と、実字母の初声か終声が揃った音節に1つ保持する。2つ目を打つと置き換え、次の字母で傍点付きの音節を確定する。音節がなければ傍点キーは素通しになる。打鍵単位の Backspace は置き換え前の傍点を復元し、最初の傍点を取り消すと字母だけが残る。音節単位（Gulja）の Backspace は傍点を含めて音節全体を削除する。

### 出力

| 音節の状態 | 出力 |
|---|---|
| 現代の L＋V（＋T） | 完成形（U+AC00–D7A3、算術合成） |
| 現代の字母1つだけ | 互換字母（ㄱ U+3131 など）。`isolated_jamo: CONJOINING` なら下の形。確定時だけ `commit_isolated_jamo` で上書きできる |
| 旧字母、V＋T など | 結合字母。欠けた L は U+115F、欠けた V は U+1160 で補う（L＋Vf、Lf＋V、Lf＋Vf＋T） |
| L＋T（V の欠落または明示した Vf） | 合成中は L＋Vf＋T、確定時は L＋Vf と Lf＋Vf＋T の二単位 |
| フィラーのみ | 合成中は Lf＋Vf、確定時は空文字列 |

明示入力した Lf（U+115F）と Vf（U+1160）は合成中のスロットを埋める。条件式で参照でき、Backspace で1打ずつ戻せる。自動補完するフィラーは描画時にだけ補う。

### API

```cpp
using namespace mozc::hangul;
auto layout = LoadBuiltinLayout("sebeolsik-390");   // キーマップ ID（＋任意でオートマトン ID）
Options user;                                        // ユーザー設定
user.set_order(Options::FILL);
Engine engine(*layout, user);

std::string_view code = CodeFromWindowsScanCode(0x25, false);  // "KeyK"
Result r = engine.ProcessKey({code, kShift, /*is_repeat=*/false});
r = engine.Backspace();
r = engine.DeleteSyllable();     // 音節単位の削除（Gulja 相当）
r = engine.Flush();              // 確定
engine.Reset();                  // 破棄
engine.SetOptions(user);         // 設定変更。合成は保ったまま次のイベントから効く
```

- `commit`: 文書に挿入する文字列（UTF-8）。preedit より前に入れる。
- `preedit`: このイベント後の preedit 全体。前回の preedit を置き換える。
- `consumed=false`: エンジンはキーを使わなかった。ホストは `commit` を入れた後、キーを自分で処理する（文字の入力、1文字削除など）。
- `KeyStroke::is_repeat`: ホストが自動リピートのキー押下で true を渡す。連打濃音には独立した2打が必要で、いずれかがリピートなら通常の結合・確定規則に従う。

## 物理キー

キーは OS の文字配列ではなく物理位置で指定する。名前は W3C UI Events の `KeyboardEvent.code`（`KeyQ`、`Digit1`、`Semicolon`、`Quote`、`IntlRo` など）。修飾キーは `Shift+`、`AltGr+` を前に付ける（`Shift+KeyR`、`AltGr+Shift+Digit1`）。Caps Lock、Ctrl/Alt のショートカット、한/영・漢字キーはホスト側で扱い、エンジンには渡さない。

Windows では `CodeFromWindowsScanCode(scan_code, extended)` でスキャンコード（セット1、`lParam` の16–23ビットと拡張フラグ）から名前を得る。テンキーは `Numpad0`–`Numpad9`、`NumpadDecimal`、`NumpadAdd`、`NumpadSubtract`、`NumpadMultiply`、`NumpadDivide`、`NumpadEnter`、`NumpadEqual`、`NumpadComma` として割り当てられる。例えば `key { key: "Numpad1" text: "1" }` は上段の `Digit1` と別の割当になる。Num Lock による数字入力とナビゲーションの切り替えはホストが扱う。未知のキーの名前は `""` になり、エンジンでは素通しになる。

### JIS キーボード

JIS（106/109）配列の追加キーと、US 配列と刻印が違うキーは次のとおり。物理位置で引くので、日本語キーボードでも 두벌식 などは同じ位置のキーで打てる。

| JIS の刻印 | スキャンコード | code | 組込みキーマップでの扱い |
|---|---|---|---|
| 半角/全角 | 0x29 | `Backquote` | US の `` ` `` と同じ位置 |
| `^` `~` | 0x0D | `Equal` | US の `=` と同じ位置 |
| `¥` `|` | 0x7D | `IntlYen` | 割当なし（素通し） |
| `@` `` ` `` | 0x1A | `BracketLeft` | US の `[` と同じ位置 |
| `[` `{` | 0x1B | `BracketRight` | US の `]` と同じ位置 |
| `:` `*` | 0x28 | `Quote` | US の `'` と同じ位置 |
| `]` `}` | 0x2B | `Backslash` | US の `\` と同じ位置 |
| `\` `_` `ろ` | 0x73 | `IntlRo` | 割当なし（素通し） |
| 無変換 / 変換 / カタカナひらがな | 0x7B / 0x79 / 0x70 | `NonConvert` / `Convert` / `KanaMode` | 割当なし。ホストが 한/영 などに使える |

韓国語キーボードの 한/영 と 한자 は `Lang1`（0x72 または E0 F2）と `Lang2`（0x71 または E0 F1）。ISO 配列の102番目のキーは `IntlBackslash`（0x56）。`IntlYen`・`IntlRo` に字母を割り当てたい場合は、キーマップを `base` で継承して `key { key: "IntlRo" ... }` を足す。

## 挙動スイッチ

オートマトンの `options` が既定値で、ユーザー設定（同じ `Options` メッセージ）が書いた項目だけを上書きする。どちらにも書かれていない項目は `layout.proto` の既定値になる。

| スイッチ | 意味 | `dubeolsik` 既定 | `sebeolsik` 既定 | 参照した既存の設定 |
|---|---|---|---|---|
| `order` | `STRICT`: L→V→T の順でしか組まない。`FILL`: 空いている役割に入れる順序補正（모아치기）。두벌식 では V だけの音節に子音が初声として入る（ㅏ ㄱ → 가） | STRICT | STRICT | libhangul `AUTO_REORDER`、ibus/fcitx5 の auto-reorder、날개셋 모아치기 |
| `move_final` | 도깨비불。母音が来たら直前の終声の最後の成分を次音節の初声にする。初声形を持たない固定終声は移らない | true | false | 두벌식 の基本動作 |
| `isolated_jamo` | 単独の現代字母を `COMPAT`（互換字母）で出すか `CONJOINING`（結合字母＋フィラー）で出すか | COMPAT | COMPAT | libhangul の出力モード（音節／字母） |
| `commit_isolated_jamo` | 単独の現代字母を確定するときの形式 | `isolated_jamo` に従う | `isolated_jamo` に従う | |
| `tense_by_double_stroke` | 連打で濃音（ㄱ ㄱ → ㄲ、終声 ㄱ ㄱ → ㄲ、ㅅ ㅅ → ㅆ）。結合規則の `group: TENSE_BY_DOUBLE_STROKE` を有効にする。**세벌식 では初声の連打（ㄲ ㄸ ㅃ ㅆ ㅉ）は常に有効で、このスイッチは終声の ㄲ ㅆ だけに効く**（390・최종 には初声の濃音を打つ方法が連打しかないため） | false | true | libhangul `COMBI_ON_DOUBLE_STROKE`、MS IME |
| `compound_final_by_strokes` | 二打で겹받침（ㄹ ㄱ → ㄺ）。off なら一打の複合終声キー（최종 の Shift キー）だけ | true | true | 날개셋 の結合表の設定 |
| `compound_vowel_by_strokes` | 二打で복모음（ㅗ ㅏ → ㅘ）。off なら ㅘ などは直接キーのある配列でしか打てない | true | true | 同上 |
| `non_choseong_combine` | 初声にならない子音の組を終声だけの音節にする（ㄱ ㅅ → ㄳ）。共用子音（`C`）キーだけが対象で、固定役割のキーは役割を変えない | true | false（効果なし） | libhangul `NON_CHOSEONG_COMBI`（libhangul・ibus-hangul・fcitx5-hangul とも既定 true） |
| `lone_vowel_takes_final` | 母音だけの音節の後の共用子音を終声にする（ㅏ ㄴ → {Vㅏ,Tㄴ}）。off なら母音を確定して新しい音節 | false | false（세벌식 は固定終声なので常に付く） | 날개셋 の初声・終声優先 |
| `backspace_by_syllable` | Backspace で音節全体を消す（Gulja）。off なら1打鍵ずつ戻す（Jaso） | false | false | macOS の Delete by、날개셋 の Backspace 単位 |

各スイッチは、組込みオートマトンのファイルに組込みキーマップごとのテスト（既定値と切り替えた値の両方）を持つ。ランダム打鍵テストは全スイッチを無作為に組み合わせて実行する。

ユーザー設定の例（`Options` のテキスト形式。設定画面や設定ファイルからこの形で渡す想定）:

```textproto
# 두벌식 を 모아치기 と連打濃音つきで使い、Backspace は音節単位
order: FILL
tense_by_double_stroke: true
backspace_by_syllable: true
```

### 既存の実装にある設定と、このエンジンでの扱い

| 出典 | 設定 | 扱い |
|---|---|---|
| libhangul | `AUTO_REORDER`（既定 false。ibus-hangul・fcitx5-hangul は true） | `order: FILL`。既定は STRICT（libhangul 本体に合わせる） |
| libhangul | `COMBI_ON_DOUBLE_STROKE`（既定 false） | `tense_by_double_stroke` |
| libhangul | `NON_CHOSEONG_COMBI`（既定 true） | `non_choseong_combine`。두벌식 の既定値も true |
| libhangul | 出力モード SYLLABLE / JAMO | `isolated_jamo` は単独字母だけ。音節全体を常に結合字母で出すモードは未実装 |
| libhangul | キーボード種別 jamo / jaso / romaja | jamo＝`C` キー、jaso＝固定役割キーとしてデータで表現。ローマ字入力は未実装 |
| ibus-hangul / fcitx5-hangul | 単語単位の確定（word-commit）、preedit モード | 未実装（単語バッファが必要。Mozc の session 側で扱う予定） |
| ibus-hangul / fcitx5-hangul | 切替キー、漢字キー、初期入力モード、漢字モード | ホスト側（TSF）の設定。エンジンの対象外 |
| 날개셋 | 동시치기（時間窓による同時打鍵）、時間間隔による濃音 | 未実装（打鍵時刻が必要） |
| 날개셋 | 「지금 글자의 성분을 계속 고치기」（役割の差し替え） | 未実装 |
| 研究ノート | 長押しの自動リピートと連打の区別 | ホストからの `is_repeat` で連打濃音を制御 |
| 研究ノート | 母音単独入力時の ㅇ 自動挿入 | 未実装 |

## データ形式

`src/hangul/layout.proto` の `Keymap` と `Automaton` を protobuf テキスト形式で書く。新しいパーサーは作らず、Mozc がすでに持つ protobuf の TextFormat を使う。

### キーマップ

```textproto
id: "dubeolsik"
name: "두벌식 (KS X 5002)"
automaton: "dubeolsik"         # 使うオートマトン
base: "..."                    # 任意。継承元のキーマップ

key { key: "KeyR" jamo: "Cㄱ" }          # 共用子音
key { key: "Shift+KeyR" jamo: "Cㄲ" }
key { key: "KeyK" jamo: "Vㅏ" }
key { key: "Shift+KeyT" text: ";" }      # 文字列（先に合成を確定してから確定）
key { key: "Slash"                       # 条件付き（갈마들이）
      case { when: "L && !V" jamo: "Vㅗ" }
      case { jamo: "Lㅋ" } }

test { name: "도깨비불"
       keys: "e k f r k"
       expect: "–｜ㄷ → –｜다 → –｜달 → –｜닭 → 달｜가" }
```

### オートマトン

```textproto
id: "sebeolsik"
name: "세벌식"
base: "..."                    # 任意。継承元のオートマトン

options { order: STRICT move_final: false tense_by_double_stroke: true }

combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄲ" group: TENSE_BY_DOUBLE_STROKE }
combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" group: COMPOUND_VOWEL_BY_STROKES }
combine { a: "Vㅡ" b: "Vㅣ" result: "Vㅢ" when: "L == ㅇ" }   # 条件付き
split { jamo: "Tㄺ" keep: "Tㄹ" move: "Lㄱ" }

test { name: "모아치기"
       keymap: "sebeolsik-390"            # オートマトンのテストは打鍵に使うキーマップを指定
       options { order: FILL }            # ユーザー設定を重ねる
       keys: "s f m"
       expect: "–｜ㄴ → –｜{Vㅏ,Tㄴ} → –｜한" }
```

### 字母の表記

| 表記 | 意味 |
|---|---|
| `Lㄱ` `Vㅘ` `Tㄳ` | 役割固定の字母。役割文字の後は互換字母、結合字母そのもの、`U+XXXX` のいずれか |
| `LU+1140` `VU+119E` `LU+115F` `VU+1160` | コードポイント表記。例は旧字母（ㅿ、ㆍ）とフィラー |
| `Cㄱ` | 共用子音。エンジンが状態から L か T を選ぶ。L 形・T 形の片方がなくてもよい（`Cㄸ` は T 形なし）。旧字の両役を持つ `Cㅿ`、`Cㆁ`、`Cㆆ`、`Cㅸ` も指定できる |

役割は Unicode の Hangul_Syllable_Type の範囲で検証する（L: U+1100–115F, A960–A97C、V: U+1160–11A7, D7B0–D7C6、T: U+11A8–11FF, D7CB–D7FB）。

### 要素

| 要素 | ファイル | 内容 |
|---|---|---|
| `key` | キーマップ | `key` は code 名（修飾キー付き可）。`jamo` / `text` / `case` のどれか1つ。空の `text` は音節だけを確定する。`case` は上から評価し、無条件の case は最後にだけ置ける |
| `combine` | オートマトン | 同じスロットで a の直後に b が来たら result。a・b・result の役割は一致させる。`group` でスイッチに結び付ける。同じ組で `ALWAYS` の無条件規則は最後に置く。スイッチ付きの無条件規則より後に同じグループの規則は置けない |
| `split` | オートマトン | 一打で入った複合終声を移動時に分ける。jamo と keep は T、move は L |
| `options` | オートマトン | 挙動スイッチの既定値 |
| `test` | 両方 | キー列と各打鍵後の期待値。下記 |

### 継承

`base` を書くと、継承元を先に適用し、その上にこのファイルを重ねる。キーマップでは同じキー、オートマトンでは同じ結合の組と同じ split がこのファイルの定義で置き換わり、`options` は書いた項目だけ上書きする。継承元のテストは継承先では実行しない（継承元で実行される）。参照ループと16段を超える継承は読込エラー。

### 読込時の検査

構文エラー（行・列つき）、未知のフィールド（キーマップに `combine` を書くなど）、未知のキー名や修飾キー、同一ファイル内のキーや split の重複、到達できない case・結合規則、役割の不一致、未知の base・オートマトン、オートマトンを指定しないキーマップ、継承ループ、条件式の構文エラーをすべて読込時にエラーにする。エラーにはどのファイルのどの要素かが入る。

省略・空文字・空白だけの `when` と、定数だけで真と判定できる条件は無条件として検査する。定数だけで偽と判定できる条件や、結合後の字母が左辺の a と同じ自己ループも読込エラーになる。

## テストケースの書式

`test.keys` は空白区切りのキー列。各キーは code 名（`KeyR`、`Shift+KeyR`、`IntlRo`）か、略記として US QWERTY でそのキーが打つ1文字（`r`、`R`、`;`）。研究ノートの打鍵表と同じ表記をそのまま写せるようにするための略記で、エンジンには物理キーとして渡る。特殊キーは `Space`、`BS`（`Backspace`）、`Flush`、`Reset`、`DelSyl`。

`test.keys` では `Repeat+KeyR` のように自動リピートを指定できる。`test.expect` は各打鍵後の `確定追加｜preedit` を `→` で区切ったもの。素通しの打鍵には3列目に `pass` を付ける。

| 記号 | 意味 |
|---|---|
| `–`（U+2013） | 空 |
| `␠`（U+2420） | 空白 |
| `{Lㅎ,Tㄴ}` | 役割ごとの未完成音節。フィラーを補った結合字母に展開する（例 U+1112 U+1160 U+11AB） |
| `｜`（U+FF5C） | 確定と preedit の区切り |

確定にはエンジンが返す文字列だけを書く。두벌식 で `r k Space` の最後は `가｜–｜pass`。同じ配列に `key { key: "Space" text: " " }` を追加すると `가␠｜–` になる。

| フィールド | 意味 |
|---|---|
| `options` | このケースだけのユーザー設定 |
| `keymap` | オートマトンのファイルでは必須。打鍵に使うキーマップ |
| `automaton` | キーマップのファイルで、キーマップ指定とは別のオートマトンで実行する（例: 두벌식 キーマップを 세벌식 オートマトンで） |

失敗すると期待値と実際の値を同じ書式で並べて表示する。`RunFileTests()` はライブラリ側にあるので、ユーザーのファイルを読み込む UI からも同じ検査を実行できる。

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
         | "last_key" ("==" | "!=") (KEY | "none") 最後の字母の物理キーと修飾キー
         | "repeat" | "last_repeat"    今回の打鍵／最後の字母の打鍵が自動リピート
         | "T_combined"                終声を2打以上から合成した
SLOT    := "L" | "V" | "T"
JAMO    := 互換字母（ㅗ）、結合字母、U+XXXX。役割は左辺のスロットから決まる
KEY     := キーマップと同じ物理キー名（Slash、Shift+KeyV など）
```

例:

| 式 | 意味 |
|---|---|
| `L && !V` | 初声だけがある（신세벌식 の「初声の直後は母音」） |
| `last == V && V == ㅗ && last_key == Slash` | `/` キーで入れた ㅗ を参照する。同じ ㅗ を入れる `v` キーとは分岐を分けられる |
| `V && !T` | 母音まであり終声が空 |
| `last == T && T_combined` | 直前の打鍵で終声を合成した。Shift による複合終声の一打入力では偽 |
| `!L && !V && !T` | 空の状態 |

`testdata/keymap_condition_demo.textproto` に、P2 の記述にある `k / f → 과` と `k f c j f → 각아` を条件言語で再現した例がある（P2 そのものではない）。

## 組込みデータ

| 種類 | ID | ファイル | 内容 |
|---|---|---|---|
| キーマップ | `dubeolsik` | `data/keymap_dubeolsik.textproto` | 두벌식 KS X 5002。26字＋Shift 7字（ㅃ ㅉ ㄸ ㄲ ㅆ ㅒ ㅖ）。数字・記号は素通し |
| キーマップ | `dubeolsik-kukgyu` | `data/keymap_dubeolsik_kukgyu.textproto` | 국규건반。`dubeolsik` オートマトンをそのまま使う 2ボル式の別配列。子音は左手の上段・ホーム段・下段に配置し、`s j` → `가`、`s k` → `기`。数字・記号は素通し |
| キーマップ | `sebeolsik-390` | `data/keymap_sebeolsik_390.textproto` | 세벌식 390。全キー（記号含む） |
| キーマップ | `sebeolsik-final` | `data/keymap_sebeolsik_final.textproto` | 세벌식 최종（3-91）。27終声すべて直接入力可。記号配置も含む |
| キーマップ | `shin-sebeolsik-p2` / `shin-sebeolsik-2012` | `data/keymap_shin_sebeolsik_p2.textproto` / `data/keymap_shin_sebeolsik_2012.textproto` | 신세벌식 P2（2018年4月改訂）と 2012（2015年3月改訂）の基本配列 |
| キーマップ | `sebeolsik-2014` | `data/keymap_sebeolsik_2014.textproto` | 갈마들이 공세벌식 3-2014。基本配列に Shift・同打鍵による複合終声を追加 |
| キーマップ | `dubeolsik-old` / `sebeolsik-old` | `data/keymap_dubeolsik_old.textproto` / `data/keymap_sebeolsik_old.textproto` | [旧字母・フィラー・傍点を入力する配列](old-hangul.md) |
| オートマトン | `dubeolsik` | `data/automaton_dubeolsik.textproto` | 共用子音、도깨비불、복모음・겹받침の二打、連打濃音（既定 off）、ㄱ ㅅ → ㄳ（既定 on） |
| オートマトン | `sebeolsik` | `data/automaton_sebeolsik.textproto` | 固定役割、厳格な順序、初声の連打濃音（常に有効）、終声の連打 ㄲ ㅆ（既定 on）、복모음・겹받침の二打 |
| オートマトン | `shin-sebeolsik` / `sebeolsik-2014` | `data/automaton_shin_sebeolsik.textproto` / `data/automaton_sebeolsik_2014.textproto` | 右手の打鍵から始まる複合中声と配列固有の結合 |
| オートマトン | `dubeolsik-old` / `sebeolsik-old` | `data/automaton_dubeolsik_old.textproto` / `data/automaton_sebeolsik_old.textproto` | 旧字母の結合規則、フィラー付きの単独字母出力、二ボル式のみ終声移動あり |

テスト用（`testdata/`）: `old-hangul-demo`（아래아 で旧字母スロットを確認するキーマップとオートマトン）、`condition-demo`（条件言語の例）。

390・최종 の記号キーは、研究ノートの字母表と OHI の配列表を照合して書いた。US QWERTY と同じ文字を出すキーは書かずに素通しにしている。

新しい3配列は 팥알 の公開配列表・入力規則から独自に記述した。対応範囲は基本配列、3-2014 の複合終声入力、および配列表にある一部の 아래아 入力。記号拡張レイヤーは対象外。 [P2 の原案と打鍵例](https://pat.im/1136)、[P2 の2018年改訂](https://pat.im/1168)、[2012 の2015年改訂](https://pat.im/978)、[3-2014 の提案](https://pat.im/1088)

2012 では Shift+I/O/P で中声を直接入力でき、`j P f` で「와」になる。P2 と 2012 の `Z D` は単独の ㆎ を結合字母 U+11A1 と初声フィラーで表す。3-2014 は `m [ [ s` で「ᄒᆢᆫ」を組み、2打で終声を組んだ直後の多役割キーは中声を入力する（`j f s e f` で「앉」を確定して「ㅏ」を合成）。 [2012 の 아래아 入力例](https://pat.im/978)、[3-2014 の入力規則](https://pat.im/1088)

모아치기 は既定でオフ。Windows の設定画面で「空いている位置に入力（모아치기）」、Fcitx5 の **Jamo input order** で **Fill empty positions (모아치기)** を選ぶと、空いている初声・中声・終声の位置へ順不同で入力できる。갈마들이 の多役割キーは押した時点の状態で役割が決まるため、Shift で中声が固定される P2 の `F k c → 각` と、終声が固定される 3-2014 の `s m f → 한` のように、先に押すキーの役割が決まっている場合に使える。

## 配列の追加方法

1. キーマップを `src/hangul/data/keymap_<名前>.textproto` に作る。既存配列の変種なら `base` で継承し、違うキーだけ書く。既存のオートマトンで足りるなら `automaton:` にその ID を書く。
2. 合成規則が既存と違う場合だけ、オートマトン `automaton_<名前>.textproto` を作る（`base` で既存を継承して差分だけ書ける）。
3. `test` に代表的な打鍵列と期待値を書く。資料の表があればそのまま写せる書式にしてある。
4. 組込みにする場合は `src/hangul/BUILD.bazel` の `mozc_embed_file` の一覧と、`layout.cc` の `#include` と `kBuiltins` に1行ずつ足す。
5. `bazelisk test //hangul:all` を実行する。`engine_test` がデータファイルのケース、全11,172音節の入力可否、全キーマップ×全オートマトンのランダム打鍵（無作為なスイッチ設定つき）を検証する。状態依存の配列には全音節テストで使う字母ごとの打鍵順も追加する。

組込みにしないデータは、実行時に `LoadLayout(keymap_text, resolver)` で読み込める（`DataResolver` で ID からファイル内容を返す。既定は組込みデータ）。

## テストの内容

| 種類 | 内容 |
|---|---|
| データファイルのケース | 11ファイル計138件。現代配列の打鍵例、挙動スイッチ、キーマップとオートマトンの組み替え、Backspace、順序補正の全6順列、記号キー、打鍵由来、および旧ハングル2配列の史料例と境界・傍点の編集 |
| 配列表の照合 | 두벌식 26キー×Shift 両層、390・최종 の L/V/T キー表を研究ノートの表と突き合わせる（データとは独立に C++ 側に書いた表） |
| 再音節化 | 単純終声14種と一打 ㄲ・ㅆ の移動、겹받침 11種で前成分が残ること、ㄸ・ㅃ・ㅉ が終声にならないこと |
| 全音節 | 5キーマップそれぞれで現代の 11,172 音節を打鍵で組み立て、preedit・確定・Backspace で空に戻るまでの段数を検査 |
| 旧字母 | 旧ハングル2配列で全357結合字母を音節に組み、打鍵単位で戻して再入力・確定できることを検査。[旧ハングル入力](old-hangul.md)の史料例も検査 |
| 算術 | 11,172 音節の合成・分解の往復、範囲外の拒否、互換字母の対応 |
| 物理キー | キー名の解析、US 表記との往復、Windows スキャンコード（JIS の追加キー、한/영・한자、テンキーと拡張ナビゲーションの区別） |
| ランダム打鍵 | （5キーマップ×4オートマトン＋テスト用2種）×512列（各128打、固定シードで未定義キー・JIS キー・連打・Backspace・Flush・音節削除と各スイッチを生成）。UTF-8、現代音節の確定内容、Flush 後の空状態、Backspace で確定済みテキストに触れず入力打数以内に空に戻ることを検査。実行時間の上限はテストランナーが管理 |
| 読込検査 | キーマップとオートマトンそれぞれの各種エラー、継承、継承ループ、スイッチの既定値 |
| レビュー回帰 | 2048打の循環結合、空条件で隠れる分岐、テンキーの割当、自動リピート、明示フィラーと傍点の編集、Space の消費と素通し |

## 今回やっていないこと

- Mozc の composer・session・TSF への接続（次のタスク）。
- 旧ハングルの正規化済みテキストの取り込み、符号化された複合字母に対応しない同役字母列、KS X 1026-1 全体の適合性検証。
- 上の「既存の実装にある設定」の表で未実装としたもの（単語単位の確定、同時打鍵、時間による濃音、役割の差し替え、ㅇ 自動挿入、ローマ字入力、常に結合字母で出すモード）。結合字母の成分ごとの削除も後続項目。
- 結合表の `include` による共有（今は継承で共有する）。
- 순아래・신세벌식 P2 など他の配列。
