# 사용자 한글 자판

자판 파일은 글쇠의 위치를 자모나 문자에 연결하고, 오토마타 파일은 자모 결합과 음절 조합의 기본 동작을 정합니다. 두 파일을 UTF-8 텍스트로 저장하세요.

## 설치와 선택

| 환경 | 자판 폴더 |
| --- | --- |
| Windows | `%APPDATA%\mozc-ko\layouts` |
| Linux | `$XDG_CONFIG_HOME/mozc-ko/layouts` 또는 `~/.config/mozc-ko/layouts` |

폴더가 없으면 만드세요. 파일명은 `keymap_<id>.textproto`, `automaton_<id>.textproto` 형식이며, 각 파일의 `id`는 해당 파일명에 들어 있는 ID와 같아야 합니다. ID는 영문 소문자, 숫자, `_`, `-`를 써서 1~64자로 지정합니다. 내장 자판과 오토마타의 ID는 예약되어 있습니다. 폴더 바로 아래의 일반 파일만 읽으며, 파일당 64 KiB, 폴더당 자판·오토마타 파일 128개까지 읽습니다.

상속을 적용한 뒤에도 글쇠 정의가 하나 이상 있어야 합니다.

- **Windows**에서는 설정의 **한글 자판** 목록에서 이름과 ID를 보고 선택합니다. 파일을 추가하거나 고친 경우 설정 창을 다시 열어 확인하세요. 자판 파일은 백그라운드에서 읽습니다. 읽는 동안에는 직전에 확인된 사용자 자판이나 설정의 내장 자판으로 입력할 수 있습니다. 새 자판은 읽기를 마친 뒤 다음 조합부터 적용됩니다. 같은 ID로 저장한 파일을 다시 읽으려면 다른 자판을 적용한 뒤 해당 자판을 다시 적용하거나 대상 앱을 다시 시작하세요.
- **Fcitx5**에서는 **Mozc Korean** 입력기 설정의 **Custom Hangul layout**에서 선택합니다. 변경한 자판 파일은 백그라운드에서 다시 읽고, 다음 조합부터 적용합니다. **Hangul layout**에서 사용자 자판을 읽을 수 없을 때 사용할 내장 자판을 고릅니다. **Use built-in layout**을 선택하면 내장 자판만 사용합니다. 기존 설정의 사용자 자판 선택도 [Fcitx5 설정](install-fcitx5-ko.md)으로 이전됩니다.

오류 메시지는 파일명과 문제가 있는 필드나 규칙을 표시합니다. Windows 설정에서는 자판 목록 아래에서, Fcitx5 설정에서는 자판 항목의 툴팁에서 확인할 수 있습니다. 선택된 파일이 빠졌거나 유효하지 않으면 설정에 저장된 내장 자판으로 입력할 수 있습니다.

## 파일 형식

예를 들어 `keymap_my-layout.textproto`를 다음과 같이 작성합니다.

~~~textproto
id: "my-layout"
name: "연습 자판"
automaton: "my-layout"
key { key: "KeyA" jamo: "Lㄱ" }
key { key: "KeyS" jamo: "Vㅗ" }
key { key: "KeyD" jamo: "Vㅏ" }
key { key: "Shift+KeyD" text: "※" }
~~~

짝이 되는 `automaton_my-layout.textproto`는 다음과 같습니다. A, S, D 순서로 누르면 `과`를 조합합니다.

~~~textproto
id: "my-layout"
name: "연습 조합"
options { order: STRICT }
combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" }
~~~

| 필드 | 작성 방법 |
| --- | --- |
| `name` | 자판에는 화면에 표시할 이름이 필요합니다. UTF-8 기준 1~256바이트의 한 줄을 씁니다. |
| `automaton` | 자판에서 사용할 오토마타 ID입니다. 예를 들어 `dubeolsik`이나 `sebeolsik`을 바로 지정할 수도 있습니다. |
| `base` | 같은 종류의 내장 또는 사용자 파일 ID 하나를 상속합니다. 자판은 같은 글쇠의 정의를, 오토마타는 같은 결합 쌍·분리 규칙·옵션 필드를 덮어씁니다. 순환 상속은 오류입니다. |
| `key` | US 자판의 물리 위치에 해당하는 `KeyboardEvent.code`를 씁니다. 예를 들어 `KeyA`, `Digit1`, `Semicolon`, `Shift+KeyA`가 있습니다. |
| `jamo` | `L`은 초성, `V`는 중성, `T`는 종성, `C`는 초·종성 공용 자음입니다. 호환 자모나 코드 포인트를 쓸 수 있습니다. 예를 들어 `Tㄱ`, `VU+119E`, `Cㄱ`이 있습니다. 공용 자음의 두 형태는 `CU+111A/U+11B6`처럼 직접 짝지을 수도 있습니다. |
| `text` | 조합을 확정한 뒤 UTF-8 기준 최대 8192바이트의 문자열을 입력합니다. 빈 문자열은 조합만 확정합니다. 한 글자인 방점 U+302E 또는 U+302F는 현재 음절에 붙습니다. |
| `case` | 조건에 따라 글쇠 출력을 고릅니다. 예를 들어 `case { when: "L && V" jamo: "Tㄱ" }`은 초성과 중성이 있을 때 종성 ㄱ을 냅니다. 위부터 확인하며, 조건 없는 항목이 있으면 마지막에 둡니다. |
| `combine` | 같은 역할의 자모 두 개 `a`, `b`를 자모 하나 `result`로 합칩니다. `when`으로 조건을, `group`으로 설정에 연결할 수도 있습니다. |
| `split` | 도깨비불이 한 번에 입력된 겹받침 `jamo`를 옮길 때, 앞 음절에 남을 종성 `keep`과 다음 음절로 옮길 초성 `move`를 정합니다. |
| `options` | `order: STRICT`는 초·중·종성 순서를 따르고, `order: FILL`은 비어 있는 자리를 순서에 관계없이 채웁니다. `move_final`, `isolated_jamo` 등은 사용자가 설정에서 덮어쓸 수 있는 기본값입니다. |

나머지 필드, 조건식과 테스트 케이스는 [layout.proto](../src/hangul/layout.proto)와 [한글 조합 엔진 문서](hangul-engine.md)를 참고하세요.

Windows와 Fcitx5에서는 Space, Enter, Backspace와 한/영·한자 전환 글쇠를 입력기가 따로 처리합니다. 글쇠 배열에는 기본 층과 Shift 층을 사용할 수 있습니다.

## XML 가져오기

입력기는 Mozc의 textproto 형식만 읽습니다. 아래 도구로 외부 자판을 입력기가 읽을 수 있는 파일로 변환할 수 있습니다.

Python 3.10 이상에서 저장소의 다음 도구를 실행합니다. 예제의 `--output`은 결과를 먼저 검토하기 위한 임시 폴더입니다. 두 파일을 위의 자판 폴더에 복사하면 선택할 수 있습니다. 도구는 같은 이름의 기존 파일을 덮어쓰지 않습니다.

XML을 UTF-8 또는 UTF-16으로 저장하세요. 변환한 파일을 공유할 때는 원본 자판과 결합표의 재배포·수정 조건을 먼저 확인하세요. 원저작자, 출처 링크, 라이선스 및 저작권 표시 등 원본에서 요구하는 내용을 변환한 파일과 함께 제공하세요. 파일 형식을 변환해도 원본의 이용 조건은 그대로 적용됩니다.

~~~sh
python tools/ko/import_layout.py my-keyboard.xml --id my-xml --output imported
python tools/ko/import_layout.py my-typing.ist --id my-ist --output imported
python tools/ko/import_layout.py my-keyboard.key --nalgaeset-automaton my-generator.xml --id my-key --output imported
~~~

**libhangul** 파일은 `<hangul-keyboard>` 루트, `<map id="0">`, 선택적인 `<combination id="0">`를 읽습니다. 같은 폴더에 있는 결합표 XML을 `<include file="rules.xml"/>`로 지정할 수도 있습니다. `jamo`와 `jamo-yet`의 자음에는 가능한 경우 초·종성 공용 규칙을, `jaso`와 `jaso-yet`에는 글쇠별 고정 역할을 적용합니다. 로마자 입력 방식과 여러 개의 맵은 변환할 수 없습니다.

**날개셋** 제어판에서는 글쇠배열(`.key`)이나 입력기 유형(`.ist`)을 **XML 형식**으로 저장하세요. 가져오기 도구는 `KeyTable` 또는 `InputEntry`를 읽습니다. 별도 파일을 지정할 때는 `GeneratorSetting`, `AutomataTable`, 또는 지원하는 표만 담은 `ConfigurationScheme`이 최상위 요소여야 합니다.

- 글쇠에는 `H3|G_`, `H3|_G`, `H2|G_`, `H2J|A_`와 같은 고정 자모 명칭 또는 일반 문자 코드(`0x203B` 등)를 쓸 수 있습니다.
- 조합에는 이어치기(`SEQUENTIAL`) 내정값과 같은 역할 안의 정적 `UnitMixTable` 결합을 변환합니다. `UnitMixTable`의 `DOOBEOLSIK`, `SEBEOLSIK` 내정값은 대응하는 Mozc 내장 조합을 바탕으로 변환합니다.
- 바이너리 저장 파일, 종합 설정(`.set`), 사용자 상태 전이 수식, 숫자형 날개셋 내부 낱자 서열, 가상 낱자, 특수 명령은 지원하지 않습니다. 도구가 오류를 표시하면 해당 글쇠나 규칙을 확인하고, 표현 가능한 동작은 위의 `key`, `case`, `combine`, `options`로 직접 옮겨 주세요. 프로그램별 세부 동작 차이가 있으므로 변환 후 실제 입력을 확인하세요.

## 참고 자료

- 날개셋 11.01 도움말의 XML 지원(`cp_xml.htm`), 상수 명칭(`ncnotation.htm`), 오토마타(`arc_automata.htm`, `cp_automata.htm`), 낱자 결합(`arc_mixunit.htm`)을 확인했습니다. [날개셋 공식 배포](https://smlooking4u.mycafe24.com/ngs_download.htm)
- XML 요소와 속성 이름을 확인했습니다. [날개셋 XML 상호운용 사양](https://github.com/chaotic-ground/nalgaeset-reverse-spec) (lens0021, CC BY 4.0)
- 자판 파일과 입력기 설정을 비교했습니다. [팥알의 글쇠배열·입력기 유형 설명](https://pat.im/949), [libhangul 자판 XML](https://github.com/libhangul/libhangul/tree/main/data/keyboards), [IBus Hangul의 자판 설정 논의](https://github.com/libhangul/ibus-hangul/issues/86), [Kime 설정 문서](https://github.com/Riey/kime/blob/develop/docs/CONFIGURATION.ko.md), [Nabi 입력기 문서](https://github.com/libhangul/nabi).

변환기는 파일 형식과 동작을 참고하여 별도로 구현했습니다.
