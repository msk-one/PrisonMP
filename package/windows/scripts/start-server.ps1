# Starts the PrisonMP server in this window. Type status or quit here.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

Request-ServerConfig
$port = Get-ServerConfigValue 'listen_port'
Write-Host "PrisonMP server on UDP port $port. Forward that port on your router for friends outside your network."
Write-Host (Get-JoinPasswordText)
if (Get-ServerConfigValue 'admin_web') {
    Write-Host 'The admin panel (players, kick, ban, speed, save, restart, stop): admin-panel.bat in this folder, or "My server''s admin panel" in the Start menu.'
}
if ((Get-ServerConfigValue 'host_admin') -eq '1') {
    Write-Host 'You are an admin of this server when you play from this PC. /help in the game''s chat lists the commands.'
} else {
    Write-Host 'To be an admin of this server when you play from this PC, add the line host_admin=1 to server.conf and start it again.'
}
$addresses = Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
    Where-Object { $_.IPAddress -notlike '127.*' -and $_.IPAddress -notlike '169.254.*' } |
    ForEach-Object { $_.IPAddress }
if ($addresses) { Write-Host "This PC's local addresses: $($addresses -join ', ')" }
# Paths in server.conf, and ip.key next to it, are relative to this folder.
Set-Location -LiteralPath $PackageRoot
# "restart" on the console or in the admin panel ends the server with code 75: start it again.
do {
    & '.\bin\prisonmp_server.exe' --config server.conf
    $again = $LASTEXITCODE -eq 75
    if ($again) { Write-Host 'Restarting the server...' }
} while ($again)
