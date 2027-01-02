# Zet de bestanden van een release klaar in ..\work\release\<versie> (of -Out). Publiceert niets.
#   powershell -ExecutionPolicy Bypass -File tools\release.ps1 [-Out <map>]
# Alleen eigen bestanden: nooit spelbestanden, nooit de ingepakte exe of .bin.
param([string]$Out, [string]$SignTool = "C:\DEV\GamesDev\twofly\tools\sign.ps1")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$work = "$(Split-Path -Parent $root)\work"
$version = (Get-Content "$root\VERSION" -TotalCount 1).Trim()
& "$PSScriptRoot\build.ps1"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
# Our own program is signed before anything is packed or hashed: every byte written to it later breaks the signature.
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $SignTool "$work\build\Release\swat4online.dll"
if ($LASTEXITCODE) { throw "signing failed or is not set up (exit $LASTEXITCODE): no release without signatures" }
# Bind the launcher to the final signed bytes, never to the writable fallback plan alone.
$paired = "$work\build\Release\swat4online.dll"
$hash = (Get-FileHash -LiteralPath $paired -Algorithm SHA256).Hash
& "$PSScriptRoot\build.ps1" -PairedDll $paired
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if ((Get-FileHash -LiteralPath $paired -Algorithm SHA256).Hash -ne $hash) { throw "signed DLL changed" }
if (-not $Out) { $Out = "$work\release\$version" }
$out = $Out
if (Test-Path $out) { Remove-Item -Recurse -Force $out -Confirm:$false }
New-Item -ItemType Directory $out | Out-Null
Copy-Item "$work\build\Release\SWAT 4.exe" "$out\swat4-online-launcher.exe"
Copy-Item "$work\build\Release\swat4online.dll" "$out\swat4online.dll"
Copy-Item "$root\twofly.json" "$out\twofly.json"
function Get-Line([string]$file) { "{0} {1}" -f (Get-FileHash "$out\$file" -Algorithm SHA256).Hash.ToLower(), (Get-Item "$out\$file").Length }
$lines = @(
    "version $version"
    "file $(Get-Line 'swat4online.dll') __mod__\swat4online.dll swat4online.dll"
    "launcher $version $(Get-Line 'swat4-online-launcher.exe') swat4-online-launcher.exe"
)
[IO.File]::WriteAllText("$out\mod-manifest.txt", ($lines -join "`n") + "`n")
# checksums.txt: sha256sum-formaat van alle assets, ook van het manifest zelf.
$sums = @("mod-manifest.txt", "swat4online.dll", "swat4-online-launcher.exe", "twofly.json") | ForEach-Object {
    "{0} *{1}" -f (Get-FileHash "$out\$_" -Algorithm SHA256).Hash.ToLower(), $_
}
[IO.File]::WriteAllText("$out\checksums.txt", ($sums -join "`n") + "`n")
Get-ChildItem $out | Select-Object Name, Length
