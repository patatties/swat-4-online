# Stuurt een achtergrondtest aan. Het spel draait op een onzichtbaar bureaublad, zonder geluid of muis.
#   test.ps1 start [-Game swat4|tss] [-Out <map met SWAT 4.exe>] [-TestHome <profielmap>] [-GameArgs ...] [-Peer 1..4] [-Steam] [-Screen 3440x1440]
#   test.ps1 send "click 400 300" "wait 500" "shot menu.bmp"
#   test.ps1 shot -Name menu.png     (wacht op de afdruk en zet hem om naar png)
#   test.ps1 status | stop
param(
    [Parameter(Position = 0)][string]$Do = "status",
    [Parameter(Position = 1, ValueFromRemainingArguments = $true)][string[]]$Lines,
    [string]$Game = "swat4", [string]$Out = "$PSScriptRoot\..\..\work\out", [string]$TestHome = "$PSScriptRoot\..\..\work\home",
    [string]$Name = "shot.png", [string]$GameArgs = "", [int]$Peer = 0, [switch]$Steam, [string]$Screen = ""
)
$ErrorActionPreference = "Stop"
$Out = [IO.Path]::GetFullPath($Out)
$TestHome = [IO.Path]::GetFullPath($TestHome)
$test = "$TestHome\test"
$pidFile = "$TestHome\test.pid"
function Get-Test { if (Test-Path $pidFile) { Get-Process -Id (Get-Content $pidFile) -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$TestHome\*" } } }
function Send-Lines([string[]]$l) {
    $until = (Get-Date).AddSeconds(30)
    while ((Test-Path "$test\cmd.txt") -or (Test-Path "$test\cmd.busy")) { if ((Get-Date) -gt $until) { throw "het spel leest geen opdrachten" }; Start-Sleep -Milliseconds 100 }
    [IO.File]::WriteAllText("$test\cmd.new", ($l -join "`n") + "`n")
    Move-Item "$test\cmd.new" "$test\cmd.txt" -Force
}
switch ($Do) {
    "start" {
        if (Get-Test) { throw "er draait al een test" }
        New-Item -ItemType Directory -Force $test | Out-Null
        $env:SWAT4ONLINE_TESTMODE = "1"; $env:SWAT4ONLINE_HOME = $TestHome; $env:SWAT4ONLINE_NOUPDATE = "1"
        $env:SWAT4ONLINE_TESTPEER = $(if ($Peer) { "$Peer" } else { $null }); $env:SWAT4ONLINE_TESTSTEAM = $(if ($Steam) { "1" } else { $null })
        $env:SWAT4ONLINE_TESTSCREEN = $(if ($Screen) { $Screen } else { $null })
        $p = Start-Process "$Out\SWAT 4.exe" -ArgumentList "$(if ($Game -eq "swat4") { "--original" } else { "--tss" }) $GameArgs" -PassThru; $null = $p.Handle; $p.WaitForExit()
        if ($p.ExitCode) { Get-Content "$TestHome\logs\launcher.log", "$TestHome\logs\mod.log" -Tail 5; throw "starten mislukt ($($p.ExitCode))" }
        $line = Get-Content "$TestHome\logs\launcher.log" -Tail 1
        if ($line -notmatch 'pid (\d+)') { throw "geen pid: $line" }
        Set-Content $pidFile $Matches[1]
        "gestart, pid $($Matches[1])"
    }
    "send" { Send-Lines $Lines }
    "shot" {
        $bmp = "$test\shot.bmp"
        Remove-Item $bmp -ErrorAction SilentlyContinue
        Send-Lines @("shot shot.bmp")
        $until = (Get-Date).AddSeconds(10)
        while (-not (Test-Path $bmp)) { if ((Get-Date) -gt $until) { throw "geen afdruk: het spel tekent niet" }; Start-Sleep -Milliseconds 100 }
        Add-Type -AssemblyName System.Drawing
        $b = [Drawing.Image]::FromFile($bmp); $b.Save("$test\$Name", [Drawing.Imaging.ImageFormat]::Png); $b.Dispose()
        "$test\$Name"
    }
    "status" {
        $p = Get-Test
        if ($p) { "draait: pid $($p.Id), reageert=$($p.Responding), cpu=$([int]$p.CPU)s, geheugen=$([int]($p.WorkingSet64/1MB)) MB, frames=$(Get-Content "$test\frames.txt" -ErrorAction SilentlyContinue)" } else { "draait niet" }
    }
    "stop" { Get-Test | Stop-Process -Force -Confirm:$false; "gestopt" }
}
