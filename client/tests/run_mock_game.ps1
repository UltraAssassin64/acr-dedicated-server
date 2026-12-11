# Runs the mock game against a dinput8.dll. Usage: run_mock_game.ps1 <mockgame dir> <dinput8.dll>
param([string]$MockDir, [string]$Injector)
$ErrorActionPreference = "Stop"
$work = Join-Path $env:TEMP ("acr-mock-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path "$work\orbit\saves" | Out-Null
Copy-Item "$MockDir\*" $work
Copy-Item $Injector "$work\dinput8.dll"
Set-Content -NoNewline -Path "$work\orbit\saves\1.sav" -Value "olddd"
Set-Content -Path "$work\orbit\saves\manifest.ini" -Value "[save_1]`r`nid=1`r`nname=AC2[-1]-tm_old"
Set-Content -Path "$work\acr-client.ini" -Value "[Server]`r`nHost=127.0.0.5`r`n[Account]`r`nUsername=TestUser`r`nPassword=TestPass"
Push-Location $work
& .\ACRMP.exe
$rc = $LASTEXITCODE
Pop-Location
Get-Content "$work\acr-client.log"
if ($rc -ne 0) { throw "mock game failed ($rc)" }
