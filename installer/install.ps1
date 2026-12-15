# Lean Windows one-line installer:
#   irm https://github.com/Lukas-dev1/lean-windows/releases/latest/download/install.ps1 | iex
# Downloads lean-windows-setup.exe from the latest release, checks it against the published SHA-256 and runs it.
$ErrorActionPreference = 'Stop'
$base = 'https://github.com/Lukas-dev1/lean-windows/releases/latest/download'
$exe = Join-Path $env:TEMP 'lean-windows-setup.exe'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Invoke-WebRequest "$base/lean-windows-setup.exe" -OutFile $exe -UseBasicParsing
$raw = (Invoke-WebRequest "$base/SHA256SUMS.txt" -UseBasicParsing).Content
if ($raw -is [byte[]]) { $raw = [Text.Encoding]::ASCII.GetString($raw) }
$line = $raw -split "`n" | Where-Object { $_ -match '\s\*?lean-windows-setup\.exe\s*$' } | Select-Object -First 1
if (-not $line) { throw 'The release has no checksum for lean-windows-setup.exe' }
$want = ($line.Trim() -split '\s+')[0]
$have = (Get-FileHash $exe -Algorithm SHA256).Hash
if ($have -ne $want) { Remove-Item $exe; throw "Checksum mismatch: expected $want, got $have" }
Start-Process $exe -Wait