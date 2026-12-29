# Runs the mock game against a dinput8.dll. Usage: run_mock_game.ps1 <mockgame dir> <dinput8.dll>
param([string]$MockDir, [string]$Injector, [switch]$Offline, [switch]$Console)
$ErrorActionPreference = "Stop"
$work = Join-Path $env:TEMP ("acr-mock-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path "$work\orbit\saves" | Out-Null
Copy-Item "$MockDir\*" $work
Copy-Item $Injector "$work\dinput8.dll"
Set-Content -NoNewline -Path "$work\orbit\saves\1.sav" -Value "olddd"
Set-Content -Path "$work\orbit\saves\manifest.ini" -Value "[save_1]`r`nid=1`r`nname=AC2[-1]-tm_old"
$ini = "[Server]`r`nHost=127.0.0.5`r`n[Account]`r`nUsername=TestUser`r`nPassword=TestPass`r`n"
if ($Offline) {
  # Nothing listens on 127.0.0.5, so the injector must start its built-in server and send the game to 127.0.0.1.
  $ini += "[Offline]`r`nMode=auto`r`nProbeTimeoutMs=500`r`n"
  $env:ACR_MOCK_EXPECT = "127.0.0.1"; $env:ACR_MOCK_HTTP = "1"
} else {
  $ini += "[Offline]`r`nMode=off`r`n"
  $env:ACR_MOCK_EXPECT = "127.0.0.5"; $env:ACR_MOCK_HTTP = "0"
}
if ($Console) { $ini += "[Debug]`r`nConsole=1`r`n"; $env:ACR_MOCK_CONSOLE = "1" } else { $env:ACR_MOCK_CONSOLE = "0" }
Set-Content -Path "$work\acr-client.ini" -Value $ini
Push-Location $work
& .\ACRMP.exe
$rc = $LASTEXITCODE
Pop-Location
Get-Content "$work\acr-client.log"
if ($Offline) { Get-Content "$work\acr-offline\server.log" -ErrorAction SilentlyContinue }
if ($rc -ne 0) { throw "mock game failed ($rc)" }
