# mozc-ko 사용자 안내서

이 안내서의 Windows 동작은 VM 2차 수정이 포함된 `integration-vm3` 기준입니다. 이전 빌드와의 차이 및 앱별 확인 항목은 [알려진 문제](#알려진-문제)를 참고하세요.

## 설치와 제거

### Windows MSI

1. Windows 10 1809 이상 또는 Windows 11의 x64 환경에서 `mozc-ko.msi`를 준비합니다. 소스에서 만들려면 [Windows 빌드 안내서](build-windows-ko.md)를 참고하세요.
2. Windows **설정 → 시간 및 언어 → 언어 및 지역**에서 **한국어(대한민국)**를 추가합니다. 열어 둔 문서를 저장하고 MSI를 실행합니다. 관리자 권한이 필요합니다.
3. 한국어 **언어 옵션 → 키보드**에서 **mozc-ko**를 확인합니다. 설치 시 현재 계정에 활성화되지 않았다면 여기서 추가합니다.
4. 메모장의 편집 영역을 클릭하고 `Win+Space`를 눌러 **mozc-ko**를 선택합니다. `한/영`, 오른쪽 Alt 또는 작업 표시줄의 모드 버튼으로 `가`와 `A`를 전환합니다.

설치된 `mozc-ko\documents\unicode_notice.txt`에서 Unicode 17.0과 CLDR 48 데이터의 사용 조건과 출처를 확인할 수 있습니다.

제거하려면 다른 입력기로 전환하고 mozc-ko를 사용한 앱을 닫습니다. **설정 → 앱 → 설치된 앱 → mozc-ko → 제거**를 선택하거나 해당 MSI로 `msiexec /x .\mozc-ko.msi`를 실행합니다. DLL을 사용하는 앱이 남아 있으면 Windows가 다시 시작을 요청할 수 있습니다. 제거를 실행한 계정의 입력 방식에서 항목이 해제됩니다. 다른 계정의 키보드 목록에 항목이 남아 있다면 그 계정의 한국어 언어 옵션에서 제거합니다. 사용자 사전과 학습 기록을 정리하려면 [개인정보 및 기록 지우기](#개인정보-및-기록-지우기)를 참고하세요.

### Linux Fcitx5

1. Fcitx5와 사용할 앱의 GTK·Qt 또는 데스크톱용 프런트엔드를 설치합니다. [Fcitx5 데스크톱 설정](https://fcitx-im.org/wiki/Setup_Fcitx_5/en)
2. [설치 명령](install-fcitx5-ko.md#インストール)으로 `fcitx5-mozc-ko.so`, 애드온·입력 방식 설정 파일과 `mozc_server`를 설치합니다. 빌드 대상과 의존성은 [개발자 안내서](mozc-ko-development.md#linux-fcitx5)를 참고하세요.
3. 데스크톱에 로그인한 사용자로 `/usr/local/lib/mozc-ko/mozc_server --fcitx5_korean`을 실행합니다. 계속 사용하려면 세션 자동 시작에 등록합니다. Fcitx5를 다시 시작한 후 `fcitx5-configtool`에서 **Mozc Korean**을 추가합니다. [Fcitx5 설정 도구](https://fcitx-im.org/wiki/Configtool_%28Fcitx_5%29/en)

제거 절차와 삭제할 파일은 [Fcitx5 제거](install-fcitx5-ko.md#アンインストール)를 참고하세요.

## 자판과 조합 설정

Windows에서는 작업 표시줄의 입력 방식 메뉴에서 **한국어 설정(Korean settings)**을 엽니다. 조합·한자 변환 중 바꾼 자판은 조합·변환을 마친 뒤 적용됩니다. 자판 선택은 설정 화면과 `HKCU\Software\mozc-ko`의 `KoreanLayout` 값에 공통으로 적용됩니다. 값이 없거나 유효하지 않을 때는 기존 설정 파일의 자판이 사용됩니다. 대체 키 등 다른 레지스트리 호환 값은 해당 항목을 설정 화면에서 저장할 때까지 기본값으로 쓰입니다. [Windows 설치 문서](install-ko.md#配列と代替キー) · [후보 설정](korean-suggestions.md#設定)

Fcitx5에서는 프로필의 `korean-fcitx5.textproto`를 편집한 뒤 다른 입력 방식으로 전환했다가 돌아옵니다. `$HOME/.mozc`가 있으면 해당 디렉터리, 그 외에는 `${XDG_CONFIG_HOME:-$HOME/.config}/mozc`가 기본입니다. 별도 프로필을 쓰려면 Fcitx5와 mozc-ko 서버 모두에 같은 절대 경로의 `MOZC_KO_PROFILE_DIR`를 지정합니다. [설정 예제](install-fcitx5-ko.md#入力と設定) · [설정 스키마](../src/protocol/config.proto)

| 자판 | 설정 값 | 지원 및 입력 예 |
| --- | --- | --- |
| 두벌식 | `DUBEOLSIK` / 0 | Windows·Fcitx5 기본. 자음이 초성·종성을 겸함. `r k` → `가`. |
| 세벌식 390 | `SEBEOLSIK_390` / 1 | Windows·Fcitx5. 초성·중성·종성의 키가 나뉨. `k f x` → `각`. |
| 세벌식 최종(3-91) | `SEBEOLSIK_FINAL` / 2 | Windows·Fcitx5. 390과 종성·기호 배치가 다름. `k f` → `가`. |
| 두벌식 옛한글 | `DUBEOLSIK_OLD` / 3 | Windows. 두벌식에 옛자모를 더함. `Shift+K` → 아래아. |
| 세벌식 최종 옛한글 | `SEBEOLSIK_OLD` / 4 | Windows. 세벌식 최종에 옛자모를 더함. US 기준 `?` → 아래아. |
| 국규건반 | `DUBEOLSIK_KUKGYU` / 8 | Windows·Fcitx5. 두벌식과 같은 조합, 건반 배치가 다른 두벌식. `s j` → `가`, `s k` → `기`, `t j f` → `한`. |

키는 US QWERTY의 물리 위치를 기준으로 설명합니다. 옛한글의 방점, 채움 문자와 변경된 숫자·기호는 [옛한글 키표](old-hangul.md#追加キー)를 참고하세요. 글자가 네모로 보이면 옛한글 결합 자모를 지원하는 글꼴로 확인하세요. [두벌식 키맵](../src/hangul/data/keymap_dubeolsik.textproto) · [390 키맵](../src/hangul/data/keymap_sebeolsik_390.textproto) · [최종 키맵](../src/hangul/data/keymap_sebeolsik_final.textproto) · [JIS 키 위치](hangul-engine.md#jis-キーボード)

조합 옵션은 Fcitx5에서 `engine_options { ... }` 안에 씁니다. 기본값을 쓰려면 항목을 생략합니다. 옛한글 자판의 홀자모 기본 출력은 결합 자모입니다.

| 조합 옵션 | 동작 | 두벌식 / 세벌식 기본값 |
| --- | --- | --- |
| `order` | `STRICT`는 초성→중성→종성 순서. `FILL`(모아치기)은 역할이 정해진 자모를 빈 자리에 채움. | `STRICT` / `STRICT` |
| `move_final` | 도깨비불 동작. 모음이 이어질 때 옮길 수 있는 받침을 다음 초성으로 이동. | 켬 / 끔 |
| `isolated_jamo` | 홀자모를 호환 자모(`COMPAT`) 또는 채움 문자를 넣은 결합 자모(`CONJOINING`)로 표시. | 현대 두벌식·세벌식 `COMPAT`, 옛한글 두 자판 `CONJOINING` |
| `commit_isolated_jamo` | 홀자모를 확정할 때만 위의 출력 방식을 덮어씀. | 조합 설정 따름 |
| `tense_by_double_stroke` | 연타로 된소리를 만듦. 키를 길게 눌렀을 때의 자동 반복은 제외. | 끔 / 켬 |
| `non_choseong_combine` | 공용 자음으로 초성 없이 겹받침을 만듦. 예: `ㄱ+ㅅ` → `ㄳ`. | 켬 / 끔 |
| `lone_vowel_takes_final` | 초성 없는 모음 뒤의 공용 자음을 받침으로 붙임. | 끔 / 끔 |
| `backspace_by_syllable` | 조합 중 Backspace 한 번으로 음절 전체를 지움. 끄면 조합을 한 타씩 되돌림. | 끔 / 끔 |
| `compound_final_by_strokes` | 받침을 두 번 쳐 겹받침을 만듦. 한 키에 배정된 겹받침은 그대로 입력 가능. | 켬 / 켬 |
| `compound_vowel_by_strokes` | 모음을 두 번 쳐 복모음을 만듦. 예: `ㅗ+ㅏ` → `ㅘ`. | 켬 / 켬 |

[조합 옵션 정의](../src/hangul/layout.proto) · [자판별 기본값](../src/hangul/data)

## 키보드 단축키

| 키 | 동작 |
| --- | --- |
| `Win+Space` | Windows 입력 방식 목록에서 mozc-ko 선택. |
| `한/영` 또는 오른쪽 Alt | 한글/영문 전환. 설정에서 `한/영`, 오른쪽 Alt, Shift+Space, 오른쪽 Ctrl 중 여러 키를 고를 수 있음. 기본은 `한/영`과 오른쪽 Alt. |
| `한자` 또는 오른쪽 Ctrl | 한자 변환 또는 자음 한 글자의 기호 변환. 오른쪽 Ctrl 대체 키는 설정에서 끌 수 있음. |
| `Backspace` | 진행 중인 조합을 되돌림. 조합이 끝난 뒤에는 앱이 처리. |
| `Space` | 일반 조합을 확정하고 반각 공백 입력. 한자 후보에서는 다음 페이지. |
| `Enter` | 조합 또는 선택한 후보 확정. Windows는 기본적으로 첫 Enter로 조합만 확정하고, 다음 Enter를 앱에 전달. `KoreanEnterPassThrough` DWORD를 `1`로 설정하면 조합을 확정한 뒤 수정 키 없는 Enter도 앱에 전달. |
| `Tab` | 입력 후보의 첫 항목 또는 이동해 둔 항목을 적용. 한자 후보에서는 이전 페이지. |
| `↑` / `↓`, `Page Up` / `Page Down` | 후보 선택 이동 / 한자 후보 페이지 이동. |
| 표시된 숫자 키, `Esc` | 후보 선택 / 후보 취소. |
| `Ctrl+Shift+F12` | 영문 모드에서 입력한 두벌식 타자열 복구 후보. |
| `←` / `→`, `Shift+←` / `Shift+→` | Windows 무공백 조합에서 구간 선택 / 경계 크기 조절. |
| `Ctrl+Alt+Shift` + `F7` / `F8` / `F10` / `F12` | 무공백 조합에서 커서 왼쪽 / 오른쪽 / 구간 나누기 / 다음 구간과 합치기. 설정에서 `Home` / `End` / `Page Up` / `Page Down`으로 바꾸거나 끌 수 있음. |
| `Ctrl+Alt+Shift+F6` 또는 `Ctrl+Alt+Shift+Insert` | 무공백 모드 전환. 설정에서 사용할 키 하나를 지정하며 기본은 꺼짐. |

무공백 조합 단축키의 Ctrl과 Alt는 왼쪽 키를 사용하세요. 후보 창이나 앱이 키를 처리하는 경우에는 해당 입력 상태에 따라 동작합니다. [Windows 키 처리](../src/win32/tip/tip_keyevent_handler.cc) · [Fcitx5 키 처리](../src/unix/fcitx5/key_event.cc)

## 한자와 기호

두벌식으로 `gkrry`를 눌러 `학교`를 입력한 뒤 `한자`를 눌러 `學校`를 선택합니다. `학교에서`처럼 조사·어미가 붙은 어절은 분석된 명사 범위를 먼저 제안할 수 있으므로 범위를 확인하고 선택하세요. `한자`를 반복하면 사용 가능한 명사 범위, 전체 읽기 및 음절별 후보를 순회합니다. 음절별 후보에서 한글을 그대로 둘 수 있습니다. `ㄱ` 하나를 조합하고 `한자`를 누르면 기호 목록이 열립니다. [한자 후보 구현](../src/session/korean_hanja.cc) · [한자와 기호 데이터](../src/hanja/README.md)

앱이 주변 텍스트 조회와 범위 편집을 지원하면 이미 입력한 한글을 선택한 뒤 `한자`로 다시 변환할 수 있습니다. Windows에서는 방금 확정한 단어를 변환하거나, 앱이 범위 편집을 지원하면 확정된 한글 단어 안에 커서를 놓고 양쪽 범위를 찾아 변환할 수 있습니다. 변환 창에서 `Esc`를 누르면 원래 입력으로 돌아갑니다. 앱 메뉴에서 시작하는 TSF 재변환은 별도의 개발 브랜치에서 지원합니다. [기준 브랜치와 후속 변경](mozc-ko-development.md#기준-브랜치와-후속-변경)

## 예측, 오타 교정, 띄어쓰기

보이는 후보는 `Tab`으로 채택할 수 있습니다. Windows에서는 캐럿 위치 정보가 준비되는 동안 앱이 제공하는 텍스트 뷰를 기준으로 후보 창을 띄울 수 있습니다. 위·아래로 후보에 초점을 맞춘 뒤 `Enter` 또는 표시된 숫자 키로 선택할 수도 있습니다. 일반 조합에서 `Space`는 입력한 글자와 공백을 확정하고 다음 단어 후보를 열 수 있습니다.

| 설정 항목 | 기본값 | 동작 |
| --- | --- | --- |
| `hangul_key_toggles`, `right_alt_toggles`, `shift_space_toggles`, `right_ctrl_toggles`, `right_ctrl_converts` | `한/영`, 오른쪽 Alt, 한자는 켬. Shift+Space와 오른쪽 Ctrl 전환은 끔 | 한/영 전환 키와 오른쪽 Ctrl 한자 대체 키 선택. 오른쪽 Ctrl 전환을 켜면 한자 대체 키보다 우선함. AltGr가 필요하면 오른쪽 Alt 전환을 끔. |
| `completion` | 켬 | 입력 중인 말의 완성 후보. |
| `next_word` | 켬 | 공백 뒤에 올 다음 어절 후보. |
| `typo` | 끔 | 알 수 없는 입력에 대해 인접 키, 누락·추가, 순서 변경 등을 고려한 교정 후보. 후보를 고르면 적용. |
| `number` | 켬 | 숫자 읽기와 원화 표기. 예: `15000` → `15,000원`. |
| `date` | 켬 | 날짜·시간 형식과 상대 날짜 후보. |
| `emoji` | 켬 | 한국어 검색어로 찾은 이모지와 얼굴 문자 후보. |
| `repair` | 켬 | 영문 모드에서 `gksrmf`를 입력한 뒤 커서가 단어 바로 뒤에 있을 때 `Ctrl+Shift+F12` → `한글` 후보. |
| `spacing` | 켬 | 조합 중인 텍스트의 띄어쓰기 후보. Windows의 `KoreanSpacingJoins` 레지스트리 목록으로 붙여 쓸 구절을 지정할 수 있음. |
| `learning` | 끔 | 완성 후보 선택 및 연속 확정 어절의 예측 학습. |
| `hanja_learning` | 켬 | 한자 선택 기록 사용 및 학습. Windows에서는 전체 기록 정책도 적용. |
| `no_space_mode`, `no_space_keys`, `no_space_toggle` | 끔 / 기능 키 / 끔 | Windows 무공백 조합, 편집 키 그룹, 전환 키. |

[후보 생성과 레지스트리 설정](korean-suggestions.md) · [설정 정의](../src/protocol/config.proto)

### Windows 무공백 입력

한국어 설정에서 무공백 입력을 켜고 한글을 이어서 입력합니다. 제안 띄어쓰기가 조합 문자열에 표시됩니다. `←`·`→`로 구간을 선택하고 `Shift+←`·`Shift+→`로 오른쪽 경계를 줄이거나 늘립니다. 세부 편집은 [키보드 단축키](#키보드-단축키)를 사용합니다. `한자`는 선택한 구간을 변환할 수 있습니다.

`Space`는 제안 띄어쓰기를 포함해 확정합니다. 끝에 별도의 공백이 필요하면 한 번 더 누릅니다. `Esc`로 띄어쓰기를 숨기고 `Enter`로 붙여 쓴 상태를 확정할 수 있습니다. 길게 입력하면 조합 버퍼가 한글 128음절에 도달할 때 앞부분 일부를 먼저 확정합니다. 경계 편집은 남은 조합 범위에 적용됩니다. [무공백 조합 구현](../src/session/korean_no_space.cc)

## Windows 사용자 사전

작업 표시줄 입력 방식 메뉴에서 사전 도구를 열고 사전을 만듭니다. 새 행에 현대 한글 **읽기**, **단어**, **품사**, 선택 사항인 **설명**을 넣습니다. 예를 들어 `학교`에 `學校`를 등록하고 `한자`로 조회할 수 있습니다. 사용자 항목은 읽기가 정확히 일치할 때 한자 후보 목록에 먼저 나오며, 완성 및 다음 단어 후보에도 사용됩니다. 한자 조회는 공백 없는 32음절 이하의 읽기를 사용하며, 읽기 하나당 모든 사전에 걸쳐 최대 1,024개를 등록할 수 있습니다.

한국어 TSV는 UTF-8 네 열(읽기, 단어, 품사, 설명)을 사용합니다. 두 열 교환 형식과 날개셋 현대 한글 읽기 형식도 지원합니다. 가져올 때 미리 보기의 형식, 인코딩과 첫 오류 행을 확인하세요. 구버전과 함께 사용한다면 먼저 사전을 내보내고 앱을 종료한 뒤 `user_dictionary.db`를 백업하세요. [교환 형식과 제한](korean-user-dictionary.md)

## 개인정보 및 기록 지우기

한국어 후보와 한자 변환은 기기의 로컬 코드와 모델로 처리합니다. Fcitx5는 같은 사용자 프로필의 로컬 소켓으로 서버에 연결합니다. 앱이 제공하는 주변 텍스트는 한자 변환 범위나 숫자·날짜·타자열 교체 대상을 찾는 데 쓰입니다. Windows에서는 전후 단어도 한자 순위에 사용할 수 있으며, 한자 이력에는 읽기와 선택한 표기를 기록합니다. 앱이 비밀번호나 보호된 입력란으로 알린 곳에서는 후보 및 학습을 제한합니다.

| 데이터 | 저장 위치와 지우는 방법 |
| --- | --- |
| 예측 학습 | 선택한 완성 후보와 연속 확정 어절 쌍을 프로세스 메모리에 보관. Windows **한국어 설정**의 기록 지우기, 또는 해당 입력기 호스트 프로세스 종료로 삭제. Fcitx5에서는 `clear_history_token`을 새 문자열로 바꾼 뒤 재활성화하거나 한국어 서버를 종료하고 다시 시작. |
| 한자 선택 기록 | 프로필의 `hanja-history.db`에 읽기와 선택 결과를 로컬 저장. Windows 입력 방식 메뉴의 **Clear Hanja history** 또는 한국어 설정의 기록 지우기 사용. Fcitx5에서 수동으로 지우려면 한국어 서버를 종료한 뒤 프로필의 `hanja-history.db`, `hanja-history.db.generation`, 저장 실패 시 남을 수 있는 `hanja-history.db.tmp`를 삭제하고 서버를 시작. |
| 사용자 사전 | Windows 프로필의 `user_dictionary.db`. 사전 도구에서 항목이나 사전을 삭제. 사전에서 고른 후보는 예측 학습 기록에 복사되지 않음. |
| 사용자 설정 | Windows 프로필 `%LOCALAPPDATA%\mozc-ko`의 `config1.db`와 `HKCU\Software\mozc-ko`의 호환 설정 값. Fcitx5는 위의 프로필 디렉터리에 `korean-fcitx5.textproto`를 사용. |

Windows에서 시크릿 모드나 기록 사용 안 함을 선택하면 예측 후보와 한자 문맥·기록 사용이 제한됩니다. 읽기 전용 기록 정책에서는 예측 후보와 새 학습을 중단하고 기존 한자 이력과 허용된 문맥은 사용할 수 있습니다. `hanja_learning`을 끄면 한자 이력과 문맥 순위가 함께 꺼집니다. [프로필 경로](../src/base/system_util.cc) · [한자 기록](../src/hanja/history.cc) · [예측 학습](../src/session/korean_suggestions.cc)

## 문제 해결

| 증상 | 확인 방법 |
| --- | --- |
| Windows에서 다른 한국어 입력기가 동작함 | 문제가 나는 앱의 입력란에 초점을 두고 `Win+Space`에서 **mozc-ko** 이름을 확인하세요. `가` 아이콘만으로는 구별하기 어렵습니다. |
| 오른쪽 Alt 또는 Ctrl이 자판 단축키와 충돌함 | 한국어 설정에서 해당 대체 키를 끄세요. 오른쪽 Alt는 AltGr와 같은 키 위치를 사용합니다. |
| Fcitx5에 Mozc Korean이 없거나 키 입력이 그대로 전달됨 | 애드온과 두 설정 파일의 경로, 서버 실행 여부, Fcitx5와 서버의 사용자·프로필 일치 여부를 확인하세요. `fcitx5-diagnose`에서 프런트엔드 상태를 볼 수 있습니다. [진단 도구](https://fcitx-im.org/wiki/Fcitx5-diagnose/en) |
| 특정 앱에서 후보 또는 확정된 텍스트의 재변환이 안 됨 | 일반 텍스트 입력란으로 다시 시도하세요. 보안 입력란, 텍스트 교체를 지원하지 않는 앱, Fcitx5 클라이언트 측 후보 UI에서는 일부 후보와 교체가 제한됩니다. |
| 무공백 입력, 옛한글, 사용자 사전 설정이 Fcitx5에서 안 보임 | 이 버전에서는 해당 기능을 Windows에서 사용하세요. Fcitx5의 현대 자판은 텍스트 설정 파일에서 선택합니다. |
| Windows 제거 후 키보드 목록에 항목이 남음 | 항목이 남은 사용자 계정에서 한국어의 키보드 옵션을 확인하세요. DLL이 계속 로드되어 있으면 앱을 종료하거나 Windows를 다시 시작하세요. |

## 알려진 문제

- Windows VM 2차에서는 Chrome 캐럿 위치 정보가 늦을 때 Tab 완성 실패, `학교`의 일부만 한자로 바뀌는 문제, 첫 Enter에 개행 삽입, 세벌식 390 저장 뒤 두벌식 적용을 관찰했습니다. 이 안내서 기준에는 관련 수정이 들어가 있습니다. 새 빌드로 Chrome 첫 후보 표시와 Tab 확정, 메모장의 `학교 → 學校` 및 Enter, 앱을 다시 열었을 때 390 적용을 확인해야 합니다.
- 확정된 글자의 재변환은 앱이 텍스트 범위를 제공하는 방식에 따라 달라집니다. Windows의 선택·커서 범위 변환과 Fcitx5의 GTK·Qt 및 Wayland·X11 조합은 실제 데스크톱에서 확인해야 합니다.
