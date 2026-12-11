# IME Tooltip

마우스가 **텍스트 입력 커서(I-beam)** 모양일 때, 현재 입력이 **한글**이면 커서 오른쪽 아래에 `가` 툴팁을 표시하는 Windows 프로그램입니다.

- 일반 포인터(화살표) 모양일 때는 표시하지 않습니다.
- 브라우저 입력창, 메모장 등 I-beam 커서를 쓰는 모든 곳에서 동작합니다.
- 실행 파일 약 24 KB, 메모리 약 1~4 MB, 대기 중 CPU 0%.

## 실행

`bin\IMETooltip.exe` 를 실행하면 작업 표시줄 알림 영역(트레이)에 `가` 아이콘이 생깁니다.
아이콘을 클릭(왼쪽/오른쪽)하면 메뉴가 열립니다.

| 메뉴 | 설명 |
|---|---|
| 크기 | 작게(20) / 보통(26) / 크게(34) / 아주 크게(44) |
| 색상 | 한글 배경색·글자색, 영문 배경색·글자색 (색 선택 대화상자) |
| 투명도 | 100% / 90% / 75% / 60% |
| 영문 입력일 때도 표시 | 켜면 영문 상태에서 `A` 를 표시 |
| 설정 파일 열기 / 다시 불러오기 | INI 를 메모장으로 열어 직접 수정 후 다시 불러오기 |
| Windows 시작 시 자동 실행 | `HKCU\...\Run` 등록/해제 |

## 설정 파일 (`bin\IMETooltip.ini`, 처음 실행 시 자동 생성)

```ini
[Tooltip]
Size=26                 ; 툴팁 높이(px, 100% 배율 기준 - 화면 배율에 맞춰 자동 확대)
Opacity=230             ; 불투명도 30~255
OffsetX=12              ; 커서로부터 오른쪽 거리
OffsetY=16              ; 커서로부터 아래쪽 거리
Corner=6                ; 모서리 둥글기 (0 = 사각형)
PollIntervalMs=120      ; I-beam 상태에서 한/영 전환을 확인하는 주기
ShowEnglish=0           ; 1 이면 영문일 때 EnglishText 표시
HangulBackColor=#1E88E5
HangulTextColor=#FFFFFF
EnglishBackColor=#616161
EnglishTextColor=#FFFFFF
FontName=맑은 고딕
HangulText=가
EnglishText=A
```

화면 가장자리에서는 툴팁이 커서 반대편으로 자동으로 옮겨집니다.

## 동작 방식 (저부하 설계)

- **커서 모양 감지**: 타이머 폴링 대신 `SetWinEventHook`(OBJID_CURSOR 위치/모양 변경 이벤트)을 사용합니다. 마우스가 움직이지 않으면 프로그램은 아무 일도 하지 않습니다.
- **한/영 상태 확인**: 커서가 I-beam 일 때만 타이머(기본 120 ms)가 돌며, 포인터로 바뀌면 즉시 멈춥니다.
  - 마우스 아래 창이 **포커스된 앱**이면 작업 표시줄의 **입력 표시기("가/A")** 상태를 UI Automation 으로 읽습니다. Chrome/Edge 같은 TSF 기반 앱은 기존 IMM32 값(`IMC_GETCONVERSIONMODE`)을 갱신하지 않아 실제와 다르게 나오기 때문입니다.
  - 포커스가 없는 다른 앱 위에 있거나 입력 표시기를 찾지 못하면, 그 창의 IME 창에 `WM_IME_CONTROL / IMC_GETCONVERSIONMODE` 를 보내 확인합니다.
- **툴팁 창**: 클릭이 통과되는(`WS_EX_TRANSPARENT`) 레이어드 창이라 입력/클릭을 방해하지 않으며 포커스도 가져가지 않습니다.
- 순수 Win32 + GDI, 표준 라이브러리 미사용, 시작 후 작업 집합(working set)을 정리합니다.

> 참고
> - 작업 표시줄의 입력 표시기가 꺼져 있으면(설정 → 시간 및 언어 → 입력 → 고급 키보드 설정 → "데스크톱 언어 표시줄 사용") 브라우저에서 정확도가 떨어질 수 있습니다.
> - 포커스가 없는 브라우저 창 위에 마우스만 올려둔 경우에는 표시가 부정확할 수 있으며, 클릭하면 즉시 바로잡힙니다.
> - 메모리: 약 1 MB, 입력 표시기 조회가 시작되면 약 3~4 MB.

## 빌드

LLVM-MinGW 가 필요합니다.

```powershell
winget install MartinStorsjo.LLVM-MinGW.UCRT
```

```powershell
.\build.ps1
```

결과물: `bin\IMETooltip.exe`
