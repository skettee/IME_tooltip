# IMETooltip 빌드 스크립트 (LLVM-MinGW 필요: winget install MartinStorsjo.LLVM-MinGW.UCRT)
$ErrorActionPreference = 'Stop'
$cxx = (Get-Command clang++ -ErrorAction SilentlyContinue).Source
if (-not $cxx) {
    $cxx = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW*" -Recurse -Filter clang++.exe -ErrorAction SilentlyContinue |
        Select-Object -First 1 -ExpandProperty FullName
}
if (-not $cxx) { throw "clang++ 를 찾을 수 없습니다. LLVM-MinGW 를 설치하세요." }

New-Item -ItemType Directory -Force "$PSScriptRoot\bin" | Out-Null
& $cxx -std=c++17 -Os -s -static -municode -mwindows -fno-exceptions -fno-rtti -fno-asynchronous-unwind-tables `
    -Wall -Wno-missing-field-initializers `
    "$PSScriptRoot\src\main.cpp" -o "$PSScriptRoot\bin\IMETooltip.exe" `
    -limm32 -lcomdlg32 -lgdi32 -luser32 -lshell32 -ladvapi32 -lole32 -loleaut32
if ($LASTEXITCODE -ne 0) { throw "빌드 실패" }
Get-Item "$PSScriptRoot\bin\IMETooltip.exe" | Select-Object Name, Length
