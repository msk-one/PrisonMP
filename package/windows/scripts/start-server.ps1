# Starts the PrisonMP server in this window. Type status or quit here.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

Request-ServerConfig
$port = Get-ServerConfigValue 'listen_port'
Write-Host "PrisonMP server on UDP port $port. Forward that port on your router for friends outside your network."
Write-Host (Get-JoinPasswordText)
$addresses = Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
    Where-Object { $_.IPAddress -notlike '127.*' -and $_.IPAddress -notlike '169.254.*' } |
    ForEach-Object { $_.IPAddress }
if ($addresses) { Write-Host "This PC's local addresses: $($addresses -join ', ')" }
# Paths in server.conf, and ip.key next to it, are relative to this folder.
Set-Location -LiteralPath $PackageRoot
& '.\bin\prisonmp_server.exe' --config server.conf
