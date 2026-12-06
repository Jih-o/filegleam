# <img src="docs/filegleam-logo.png" width="38" height="38" alt="" align="absmiddle"> FileGleam

Windows 11 x64용 파일 검색 앱입니다. C++20과 Win32로 작성했습니다. `dist\FileGleam.exe`를 실행하면 입력창이 열리고, 닫은 뒤에는 시스템 트레이에서 대기합니다.

![FileGleam에서 브랜드 관련 폴더와 파일을 검색한 실제 화면](docs/filegleam-demo.png)

**[FileGleam.exe 바로 다운로드 (Windows 11 x64)](https://github.com/Jih-o/filegleam/releases/download/v0.3.10/FileGleam.exe)**

검색창은 Windows 테마, 투명 효과, 애니메이션 설정을 따릅니다. 돋보기를 드래그하면 창을 옮길 수 있습니다.

| 조작 | 키 |
| --- | --- |
| 검색창 열기·닫기 | `Win + Space` 또는 `Ctrl + Alt + Space` |
| 검색 결과 선택 | `↑` / `↓` |
| 열기 | `Enter` 또는 더블클릭 |
| 파일·폴더 복사 | 결과를 누른 채 탐색기 폴더나 바탕화면으로 끌어 놓기. `Esc`로 취소 |
| 파일 탐색기에서 위치 보기 | `Ctrl + Enter` 또는 `Ctrl + R` |
| 경로 복사 | `Ctrl + Shift + C` 또는 우클릭 메뉴 |
| 검색창 닫기 | `Esc` |

Windows의 `Win + Space` 입력 언어 전환을 계속 쓰려면 트레이 메뉴에서 **Win + Space 사용**을 끄거나 `--alternate-hotkey`로 실행합니다.

파일명, 폴더명, 확장자, 경로를 검색합니다. `보고서 ext:pdf`, `"회의 기록"`, `path:"C:\Work\Design" 계약`처럼 입력할 수 있습니다.

탐색기에서 복사한 폴더 경로를 붙여넣으면 폴더 자체, 바로 아래 항목, 하위 폴더의 항목 순으로 표시합니다. 끝에 `\`를 붙이면 폴더 자체는 제외합니다. 파일의 전체 경로는 공백·한글·따옴표가 있어도 해당 파일 하나를 찾고, 파일명 앞부분까지만 입력하면 그 폴더 안에서 일치하는 항목을 찾습니다.

## 계산과 변환

검색창에 바로 입력하면 답이 나타납니다. 식이나 답이 길면 다음 줄에 표시합니다. `Enter`를 누르거나 **복사**를 클릭하면 결과를 복사합니다.

| 기능 | 입력 예시 |
| --- | --- |
| 계산 | `2 * (3 + 4)`, `15% of 240`, `240의 15%`, `√144`, `=2026-12-01` |
| 환율 | `100달러`, `100달러를 원으로`, `10만 원 달러`, `€200 in USD`, `100 CAD KRW` |
| 단위 | `180cm 인치`, `32°F in Celsius`, `70kg lb`, `1 GiB MiB`, `100km/h mph` |

환율은 유럽중앙은행(ECB)의 일일 기준값입니다. 답 아래에 기준일을 표시하며, 최근에 받아 둔 공개 환율표는 로컬에 저장합니다. 계산과 단위 변환은 오프라인에서도 동작합니다. [ECB 기준 환율](https://www.ecb.europa.eu/stats/policy_and_exchange_rates/euro_reference_exchange_rates/html/index.en.html)

## 색인 방식

- 실행 중인 Everything 1.4.1 이상의 색인을 공개 Windows IPC로 검색합니다. 결과를 기다리는 동안에도 검색창은 입력을 받습니다. [voidtools IPC 문서](https://www.voidtools.com/support/everything/sdk/ipc/)
- Everything을 사용할 수 없거나 `--local`로 실행하면 고정 드라이브의 이름 색인을 메모리에 구성합니다. `--root "C:\Work"`로 대상을 한 폴더로 좁힐 수 있습니다.
- 독립 모드에서 NTFS 볼륨을 읽을 권한이 있으면 MFT를 `FSCTL_ENUM_USN_DATA`로 읽고 `FSCTL_READ_USN_JOURNAL`로 변경을 반영합니다. 볼륨을 읽을 수 없으면 `FindFirstFileExW`로 폴더를 열거하고 `ReadDirectoryChangesW`를 사용합니다. 독립 색인은 앱이 다시 시작될 때 재구성합니다. [Microsoft MFT 열거 문서](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_enum_usn_data) · [Microsoft USN 저널 문서](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_read_usn_journal)

`--hidden`으로 시작하면 검색창을 표시하지 않고 트레이에서 시작합니다. 실행 옵션을 바꾸려면 트레이에서 종료한 뒤 다시 실행합니다.

## 권한과 네트워크

일반 사용자 권한으로 실행합니다. 파일 검색어와 색인은 PC에서 처리하며, Everything 연동도 같은 PC 안에서 이루어집니다. 환율 기능은 ECB의 공개 환율표를 HTTPS로 내려받아 로컬에 보관합니다. 검색어, 통화 변환 금액 및 파일 경로를 그 요청에 담지 않습니다.

`Win + Space`를 처리할 때는 Windows 키보드 훅으로 단축키 조합을 감지합니다. 키 입력 내역을 저장하거나 전송하지 않습니다.

## 빌드와 점검

Visual Studio Build Tools의 C++ 데스크톱 개발 도구와 Windows SDK가 필요합니다. PowerShell에서 실행합니다.

```powershell
.\build.ps1 -Checks
.\build\FileGleamCheck.exe everything FileGleam
.\build\FileGleamCheck.exe local 'C:\' explorer.exe
.\build\FileGleamCheck.exe watch
.\build\FileGleamCheck.exe hotkey
.\build\FileGleamCheck.exe quick
.\build\FileGleamCheck.exe fx
.\build\FileGleamPathCheck.exe local (Get-Item .\build).FullName
.\build\FileGleamPathCheck.exe everything (Get-Item .\build).FullName
.\build\FileGleamRenderCheck.exe
.\build\FileGleamShadowCheck.exe
.\build\FileGleamDragCheck.exe
```

`watch`는 임시 테스트 폴더에서 한글 이름과 확장자·경로 필터, 생성·이름 변경·이동·삭제 반영을 확인합니다. `hotkey`는 왼쪽·오른쪽 Win 키와 반복 입력 처리 로직을 확인합니다.

기본 빌드는 Windows 기본 아이콘을 사용합니다. 별도의 ICO를 쓰려면 `.\build.ps1 -AppIcon .\custom.ico`로 빌드합니다.

`FileGleamShadowCheck.exe`는 포인터에서 먼 화면 구석에 작은 테스트 창을 잠시 띄워, 밝고 어두운 바탕에서 실제 그림자 농도와 클릭 통과를 확인합니다.

## 라이선스

프로젝트는 [MIT 라이선스](LICENSE)로 공개합니다. Everything 연동은 voidtools가 공개한 IPC 형식을 사용합니다. [Everything SDK 출처 및 라이선스 고지](THIRD_PARTY_NOTICES.md)
