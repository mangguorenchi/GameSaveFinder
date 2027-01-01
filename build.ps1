$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$Src = Join-Path $Root "src"
$Build = Join-Path $Root "build"
$OutExe = Join-Path $Root "SaveFinder.exe"

New-Item -ItemType Directory -Force -Path $Build | Out-Null

Write-Host "[1/3] Compiling Windows resources (icon + manifest + 52k game save DB)..."
windres.exe -I "$Src" "$Src\resource.rc" -O coff -o "$Build\resource.o"

Write-Host "[2/3] Compiling and statically linking SaveFinder.exe..."
g++.exe -std=c++20 -O2 -s -Wall -Wextra -Wno-unused-parameter `
    -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 `
    -municode -mwindows `
    "$Src\main.cpp" `
    "$Src\database.cpp" `
    "$Src\scanner.cpp" `
    "$Src\zip_backup.cpp" `
    "$Src\dark_ui.cpp" `
    "$Build\resource.o" `
    -o "$OutExe" `
    -static -static-libgcc -static-libstdc++ `
    -lz -lcomctl32 -ldwmapi -luxtheme -lole32 -lshell32 -lcomdlg32 -luuid -lgdi32 -luser32 -ladvapi32 -lpthread

Write-Host "[3/3] Done!"
Get-Item $OutExe | Select-Object FullName, @{Name='SizeMB';Expression={[math]::Round($_.Length/1MB, 2)}}
