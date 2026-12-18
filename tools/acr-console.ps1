# Talks to the injector's research console ([Debug] Console=1 in acr-client.ini).
#   powershell -File acr-console.ps1                 interactive
#   powershell -File acr-console.ps1 "base" "d @26b52a8"   run commands and exit
[CmdletBinding(PositionalBinding = $false)]
param([int]$Port = 27999, [Parameter(ValueFromRemainingArguments = $true)][string[]]$Commands)
$client = New-Object System.Net.Sockets.TcpClient('127.0.0.1', $Port)
$stream = $client.GetStream()
$reader = New-Object System.IO.StreamReader($stream)
$writer = New-Object System.IO.StreamWriter($stream)
$writer.AutoFlush = $true
function Read-Reply { while (($line = $reader.ReadLine()) -ne $null) { if ($line -eq '.') { break }; Write-Output $line } }
Read-Reply | Out-Null
if ($Commands) {
  foreach ($c in $Commands) { Write-Output "> $c"; $writer.WriteLine($c); Read-Reply }
} else {
  while ($true) { $c = Read-Host 'acr'; if ($c -eq 'quit') { break }; $writer.WriteLine($c); Read-Reply }
}
$writer.WriteLine('quit'); $client.Close()
