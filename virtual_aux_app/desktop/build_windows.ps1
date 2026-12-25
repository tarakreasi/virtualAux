# Native Windows 10/11 Build Script for Virtual AUX (MSYS2 UCRT64 + Go)
# Prerequisites (inside MSYS2 UCRT64 terminal):
#   pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-opus
# Run in PowerShell with MSYS2 ucrt64\bin on PATH:
#   .\build_windows.ps1

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

New-Item -ItemType Directory -Force -Path "build" | Out-Null

$env:CGO_ENABLED = "1"
$env:GOOS = "windows"
$env:GOARCH = "amd64"
$env:CGO_LDFLAGS = "-static-libgcc"

Write-Host "[1/2] Running Go unit tests..." -ForegroundColor Cyan
go test -tags nolibopusfile -count=1 -v ./...

Write-Host "[2/2] Building VirtualAUX.exe (Windows GUI, zero console window)..." -ForegroundColor Cyan
go build -tags nolibopusfile -trimpath -ldflags="-s -w -H=windowsgui" -o "build\VirtualAUX.exe" .

$info = Get-Item "build\VirtualAUX.exe"
Write-Host ("SUCCESS: {0} ({1:N2} MB)" -f $info.FullName, ($info.Length / 1MB)) -ForegroundColor Green
