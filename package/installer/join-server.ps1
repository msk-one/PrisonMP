# "Join my server" in the Start menu: the game joins the server on this PC, on
# the port server.conf names.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$port = Get-ServerConfigValue 'listen_port'
if (-not $port) { $port = '27150' }
Start-Process -FilePath (Join-Path $PackageRoot 'PrisonMP Launcher.exe') -ArgumentList "prisonmp://127.0.0.1:$port"
