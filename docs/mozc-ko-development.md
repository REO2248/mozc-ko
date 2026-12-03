# mozc-ko 개발자 안내서

한국어 입력은 [`KoreanSession`](../src/session/korean_session.h)을 중심으로 동작합니다. [Windows TSF](../src/win32/tip)는 앱의 조합 범위·키·후보 창을 관리하고, [Fcitx5](../src/unix/fcitx5)는 로컬 IPC로 같은 세션 구현을 호출합니다. 키 위치 변환, 글자 조합, 한자 및 입력 후보의 계산을 플랫폼별 텍스트 삽입과 구분해 테스트할 수 있습니다.

## Windows MSI

[Windows 도구 설치 및 공유 의존성 초기화](build-windows-ko.md)를 먼저 진행합니다. 이 프로젝트의 Windows 개발 환경에서는 C++ 데스크톱 및 ATL이 포함된 Visual Studio, Windows SDK, .NET SDK, Python, Bazelisk와 PowerShell 7이 필요합니다. `src/.bazeliskrc`가 Bazel 9.0.2를 선택합니다.

다음은 이미 저장소와 브랜치가 있는 경우의 예제입니다. 기존 브랜치에 연결된 worktree가 있으면 그 worktree의 루트에서 초기화부터 실행합니다. 모든 Bazel 명령은 한 번에 하나씩 실행합니다.

```powershell
git worktree add D:/worktrees/ko-fix REO2248/ko-fix
Set-Location D:/worktrees/ko-fix
.\tools\ko\setup_worktree.ps1
```

빌드 터미널을 새로 열었다면 루트에서 초기화 스크립트를 다시 실행합니다. `src/third_party`는 Windows 사용자별 공유 의존성으로 연결됩니다. 작업별 빌드 출력과 캐시는 아래처럼 D:에 둡니다. 로컬 사용자용 `.bazelrc`는 저장소 밖에 두고 커밋하지 않습니다.

```powershell
$worktreeName = Split-Path -Leaf (Get-Location)
$outputRoot = "D:/bz/$worktreeName"
New-Item -ItemType Directory -Force $outputRoot | Out-Null
$localRc = "$outputRoot/.bazelrc"
@(
    "startup --output_user_root=$outputRoot"
    'startup --host_jvm_args=-Xmx3g'
    "build --disk_cache=$outputRoot/cache/disk"
    "build --repository_cache=$outputRoot/cache/repository"
) | Set-Content -Encoding utf8 $localRc
$env:BAZELISK_HOME = 'D:/bz/bazelisk'
Set-Location src
try {
    bazelisk "--bazelrc=$localRc" build --jobs=4 --config release_build //:package
    if ($LASTEXITCODE -ne 0) { throw "MSI build failed ($LASTEXITCODE)" }
    bazelisk "--bazelrc=$localRc" test --jobs=4 --config release_build --test_output=errors `
        //hangul/... //hanja/... //ko_morph/... //ko_predict/... //ko_spacing/... `
        //ko_typo/... //ko_rewriter:tests //config:config_handler_test `
        //session:korean_session_test //win32/tip:korean_tsf_test
    if ($LASTEXITCODE -ne 0) { throw "Tests failed ($LASTEXITCODE)" }
} finally {
    bazelisk "--bazelrc=$localRc" shutdown
}
```

MSI는 `src/bazel-bin/win32/installer/mozc-ko.msi`에 생성됩니다. 테스트만 필요하면 `build` 줄과 해당 오류 검사를 생략합니다. 문서 내 다른 Windows Bazel 예제에도 같은 `--bazelrc`와 `--jobs=4`를 적용합니다. 프로젝트 브랜치를 origin에 푸시하고 리뷰를 요청합니다. master 병합은 리뷰 후 담당자가 진행합니다.

## Linux Fcitx5

Debian 13 기준입니다. 소스와 Bazel 출력은 Linux 파일 시스템에 둡니다. Windows 개발기의 WSL을 사용한다면 D:에 저장된 Linux 배포판이나 ext4 가상 디스크를 사용합니다.

```bash
sudo apt install build-essential clang pkgconf libfcitx5core-dev libicu-dev \
  python3 zip unzip fcitx5 fcitx5-modules fcitx5-modules-dev
cd src
export CC=clang
ko_output="$HOME/bazel-output/mozc-ko"
ko_bazel=(bazelisk "--output_user_root=$ko_output" --host_jvm_args=-Xmx3g)
trap '"${ko_bazel[@]}" shutdown' EXIT
"${ko_bazel[@]}" test --jobs=4 -c opt --test_output=errors \
  //server:mozc_server //unix/fcitx5:fcitx5-mozc-ko.so \
  //unix/fcitx5:key_event_test //session:all &&
  bash unix/fcitx5/headless_test.sh
```

위 블록은 스크립트 또는 전용 셸에서 실행합니다. 셸이 종료될 때 Bazel 서버도 종료됩니다. 두 Bazel 빌드 산출물은 [Fcitx5 설치 절차](install-fcitx5-ko.md#インストール)에서 사용합니다. 헤드리스 테스트는 임시 프로필에서 Fcitx5 애드온과 한국어 서버의 합성·선택·주변 텍스트 교체를 시험합니다.

## 실제 앱에서 확인하기

- **Windows** — 설치와 제거 후에 `Win+Space`에서 실제 프로필 이름을 확인합니다. 메모장, Chrome, Electron, Word 계열 편집기와 Terminal에서 한/영, 각 자판, Enter·Space 확정, 후보 창과 선택 범위 변환을 점검합니다. Windows 언어 목록이 다른 계정에서도 예상대로 유지되는지 확인합니다. [Windows 확인 절차](install-ko.md#手動確認)
- **Linux** — GTK와 Qt, Wayland와 X11에서 Fcitx5의 서버 측 후보 창, 숫자 키 선택, 주변 텍스트 조회·삭제, 보호된 입력란을 점검합니다. [Fcitx5 프런트엔드별 확인 절차](install-fcitx5-ko.md#フロントエンドごとの確認点)
- **데이터 변경** — 생성기와 해당 C++ 모듈의 테스트를 함께 실행합니다. 자판 또는 프런트엔드 동작을 바꾼다면 관련 조합·세션 테스트와 실제 앱에서의 재현 절차도 갱신합니다.

## 데이터 생성 과정

| 데이터 | 입력과 생성 방법 | 배포 조건 |
| --- | --- | --- |
| 한글 키맵·조합 | `keymap_*.textproto`와 `automaton_*.textproto`를 함께 검사하고 내장. `//hangul/...`로 키맵, 조합, 부호, 방점 확인. [합성 엔진](hangul-engine.md) | 자체 코드·배치는 BSD-3-Clause. Unicode 결합 자모 자료의 고지는 [Unicode 라이선스](../src/hangul/data/LICENSE.unicode)에 있음. |
| 한자·기호 | libhangul에서 가져온 두 텍스트를 `src/hanja/build_tables.py`로 변환. `//hanja:data`가 표와 고지를 제공. [원본과 해시](../src/data/libhangul/README.md) · [한자 개발 문서](../src/hanja/README.md) | 두 파일의 BSD-3-Clause 고지 유지. 문맥 예제와 평가 문장은 CC0 1.0. |
| 예측 | `src/ko_predict/corpus/build_candidate.py`가 검토한 말뭉치를 점검하고 빈도·연속 어절 통계를 학습해 고지와 함께 KPB1로 묶음. `//ko_predict:data`는 체크인된 번들을 사용. [재생성·출처 검사 절차](../src/ko_predict/corpus/README.md) | 자체 문장 CC0 1.0, Tatoeba CC BY 2.0 France, 정책브리핑 KOGL 제1유형. [귀속 목록](../src/ko_predict/data/NOTICE) |
| 형태소·한자 명사 범위 | CC0 원문과 어절 주석을 `src/ko_morph/build_model.py`에 전달. `//ko_morph:data`로 KMO1 모델 생성. [주석과 분할 평가](../src/ko_morph/README.md) | 원문·주석 CC0 1.0. 비교용 Kiwi는 평가 문서에서 다룸. |
| 띄어쓰기 | `src/ko_spacing/train.py`가 CC0 학습 자료에서 가중치를 생성. 검토한 `model.bin`을 체크인하고 Bazel이 내장. [재생성과 해시](../src/ko_spacing/README.md) | 원문과 가중치 CC0 1.0, 구현 BSD-3-Clause. [고지](../src/ko_spacing/NOTICE) |
| 오타 교정 | `src/ko_typo/build_vocabulary.py`로 단어·빈도 표와 평가 데이터를 생성. ANSI/JIS 인접 키, 누락·추가·전치를 검증. [어휘 생성 및 평가](../src/ko_typo/README.md) | 자체 코드 BSD-3-Clause, 자체 학습 원문 CC0 1.0. |
| 이모지·정규화 | Unicode UCD 17.0의 NFC 자료와 CLDR 48의 한국어 주석을 사용. `generate_emoji.py`로 Unicode Emoji 17.0의 완전한 열과 대조해 TSV를 갱신하고, `//ko_rewriter:emoji_index`가 인덱스 생성. [변환기와 갱신 절차](korean-rewriters.md) | Unicode-3.0. [고지](../src/ko_rewriter/data/LICENSE.unicode) |

외부 텍스트를 추가할 때는 원본 버전, 허용 범위, 변환 내용 및 귀속을 함께 기록합니다. 빌드에 들어가는 결과물과 별도로 원문이나 참조 구현의 이용 조건을 확인합니다. 배포 파일에는 필요한 고지 전문을 포함합니다. [NOTICE](../NOTICE)

## master에 아직 병합되지 않은 변경

기준은 `origin/master`의 `9bd1c6a82`입니다. 아래 항목은 해당 원격 브랜치의 코드 또는 검증 자료에 들어 있습니다.

| 브랜치 | 검토 중인 변경 |
| --- | --- |
| `REO2248/integration-vm3` (`ce0619d55`) | 계정의 `KoreanLayout` 값을 UI와 레지스트리에서 함께 사용(`fix-vm2-layout`), 한자 전체 단어 및 호스트 재변환 수정(`fix-vm2-hanja`), TSF 캐럿 범위 확인 전 후보 배치와 TIP 예측 번들 패키지 검사(`fix-vm2-suggest`), Enter 확정·전달 수정과 `KoreanEnterPassThrough` DWORD(`fix-vm2-enter`). DWORD는 기본 `0`, `1`이면 일반 조합을 확정한 뒤 수정 키 없는 Enter를 앱에도 전달. |
| `REO2248/reconv` (`53f962e54`) / `review-reconv` (`6d35517cc`) | 앱에서 요청한 TSF 재변환, 선택 범위 전체의 입력 스코프 검사와 후속 검토. |
| `REO2248/linux-settings` (`ff2b5d06c`) | Fcitx5 설정 창, `conf/mozc-ko.conf`, 옛한글 두 자판, 시크릿 모드·기록 정책·기록 삭제, 설정 반영 오류 표시. |
| `REO2248/a11y` (`4a4310c55`) / `review-a11y` (`5f784f8a7`) | Windows 후보 UI Automation, 사전 검색 레이블, 새로 그리기 측정과 접근성 검토. |
| `REO2248/hanja-context` (`c944bec1c`) / `review-hanja-context` (`eb68dd5db`) | 형태 분석과 의미 빈도를 더한 동음어 순위, 인접 단서 및 문서 분리 평가. |
| `REO2248/typoeval` (`ec16d11e5`) / `review-typoeval` (`c65d7705e`) | 타자 오류 평가, 두벌식 비용 동점 순위, 검토 기록. |
| `REO2248/corpus2` (`8791a2096`) | 대화와 연락 글의 말뭉치 확대, 예측 번들 재학습. |
| `REO2248/perf` (`e0047a2ba`) | 한자 로딩 지연, 예측 모델 바이트 공유, TSF 및 렌더러의 시간·메모리 계측. |
| `REO2248/vm-test-report` (`893b04d93`) / `vm-test-report-2` (`033b71460`) | Windows VM 1·2차 결과와 증거. 해당 시점의 빌드에 대한 기록입니다. |

## 구현을 대조한 자료

- libhangul, IBus Hangul, kime, Nabi에서 자판 이름 및 한자 후보 동작을 비교했습니다. [libhangul](https://github.com/libhangul/libhangul) · [IBus Hangul](https://github.com/libhangul/ibus-hangul) · [kime 한국어 설정](https://github.com/Riey/kime/blob/develop/docs/CONFIGURATION.ko.md) · [Nabi](https://wiki.kldp.org/wiki.php/nabi)
- 현대 세벌식 이름과 배치는 한글문화원 자료를 수록한 팥알의 글 및 국립국어원 자판 연구와 대조했습니다. [3-90 자료](https://pat.im/1143) · [공병우 최종 자판 자료](https://pat.im/1146) · [국립국어원 한글 배열 연구](https://www.korean.go.kr/common/download.do?c_file_name=f79afb81-a760-4a5d-bbd6-8d6e467242b3_0.pdf&file_path=reportData&o_file_name=%EC%BB%B4%ED%93%A8%ED%84%B0+%ED%82%A4%EB%B3%B4%EB%93%9C%EC%9D%98+%ED%95%9C%EA%B8%80%EB%B0%B0%EC%97%B4%EC%97%B0%EA%B5%AC.pdf)
- 옛한글 조합과 키는 Microsoft·한컴·날개셋 문서와 대조했습니다. mozc-ko의 실제 키와 사전 교환 범위는 각각 저장소의 키맵과 사전 도구에서 확인할 수 있습니다. [Microsoft](https://learn.microsoft.com/en-us/globalization/input/korean-ime) · [한컴](https://help.hancom.com/hoffice100/ko-KR/IME/edit/tool_ime_keyboard_type.htm) · [날개셋 제작자의 설명](https://moogi.new21.org/tc/729?category=0)
