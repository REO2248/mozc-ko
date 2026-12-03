# mozc-ko

mozc-ko는 [Google Mozc](https://github.com/google/mozc)에서 파생된 한국어 입력기입니다. Windows에서는 TSF 입력기(MSI), Linux에서는 Fcitx5 애드온과 한국어 서버로 사용합니다.

## 설치하고 입력하기

- **Windows** — `mozc-ko.msi`를 설치한 뒤 Windows에 한국어(대한민국)를 추가하고 `Win+Space`로 **mozc-ko**를 선택합니다. [설치 및 제거](docs/mozc-ko-user.md#설치와-제거)
- **Linux** — Fcitx5 애드온과 서버를 설치하고 Fcitx5 설정에서 **Mozc Korean**을 추가합니다. [설치 및 제거](docs/mozc-ko-user.md#linux-fcitx5)

한글 모드로 바꾸려면 `한/영` 또는 오른쪽 Alt를 누릅니다. 기본 두벌식으로 `gksrmf`를 누르면 `한글`이 입력됩니다. `gkrry`로 `학교`를 입력한 뒤 `한자` 또는 오른쪽 Ctrl을 누르면 한자 후보를 볼 수 있습니다. 자음 하나만 입력하고 같은 키를 누르면 기호 후보가 열립니다.

- [사용자 안내서](docs/mozc-ko-user.md)에서 자판, 조합 설정, 단축키, 후보, 무공백 입력, 사용자 사전, 기록 삭제 및 문제 해결을 확인할 수 있습니다.
- [개발자 안내서](docs/mozc-ko-development.md)에는 빌드 및 테스트 명령, 데이터 생성 과정, master에 아직 병합되지 않은 변경이 있습니다.
- [LICENSE](LICENSE)와 [NOTICE](NOTICE)에서 코드 및 데이터의 이용 조건을 확인할 수 있습니다.

## 日本語

mozc-ko は Google Mozc から派生した韓国語入力システムです。Windows では MSI をインストールして `Win+Space` で **mozc-ko** を選びます。Linux では Fcitx5 に **Mozc Korean** を追加します。`한/영` または右 Alt で韓英を切り替え、`한자` または右 Ctrl で漢字・記号候補を開きます。

[Windows のインストールと削除](docs/install-ko.md) · [Fcitx5 の設定](docs/install-fcitx5-ko.md) · [韓国語ユーザー辞書](docs/korean-user-dictionary.md) · [開発者向け手順](docs/mozc-ko-development.md)

## English

mozc-ko is a Korean input method based on Google Mozc. On Windows, install the MSI and select **mozc-ko** with `Win+Space`. On Linux, add **Mozc Korean** to Fcitx5. Press Hangul or Right Alt to switch between Korean and Latin input. Press Hanja or Right Ctrl for Hanja and symbol candidates.

[Installation and removal](docs/mozc-ko-user.md#설치와-제거) · [Keyboard shortcuts](docs/mozc-ko-user.md#키보드-단축키) · [Build, tests, and data](docs/mozc-ko-development.md) · [Third-party notices](NOTICE)
