# Bouwt de launcher en de mod (32-bit) met Visual Studio Build Tools 2022.
#   powershell -ExecutionPolicy Bypass -File tools\build.ps1 [-Build <map>]
param([string]$Build, [string]$PairedDll)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Build) { $Build = "$(Split-Path -Parent $root)\work\build" }
$cmake = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$pair = ""
if ($PairedDll) { $pair = (Get-FileHash -LiteralPath $PairedDll -Algorithm SHA256).Hash.ToLowerInvariant() }
& $cmake -S $root -B $Build -G "Visual Studio 17 2022" -A Win32 "-DSWAT4ONLINE_PAIR_SHA256:STRING=$pair"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if ($PairedDll) {
    & $cmake --build $Build --config Release --target launcher
} else {
    & $cmake --build $Build --config Release --target launcher mod probe
}
exit $LASTEXITCODE
