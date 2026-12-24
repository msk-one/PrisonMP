# Installs the PrisonMP proxy into Prison Architect and writes prisonmp.ini.
# Interactive by default; every prompt can be answered with a parameter:
#   install.ps1 -Mode host [-Access password|open]
#   install.ps1 -Mode connect -Server 203.0.113.7:27150 -Password <password, or '' for none>
param(
    [string]$GameDir,
    [ValidateSet('host', 'connect')][string]$Mode,
    [string]$Server,
    [string]$Password,
    [ValidateSet('password', 'open')][string]$Access
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

if (-not $GameDir) { $GameDir = Find-GameDir }
if (-not $GameDir -or -not (Test-Path (Join-Path $GameDir 'Prison Architect64.exe'))) {
    throw 'Prison Architect not found. Run install again with -GameDir "<folder containing Prison Architect64.exe>".'
}
if ((Get-Sha256 (Join-Path $GameDir 'Prison Architect64.exe')) -ne $ExpectedGameSha256) {
    throw 'This Prison Architect build is not the one this PrisonMP release supports.'
}
$pops = Join-Path $GameDir 'pops_api.dll'
$original = Join-Path $GameDir 'pops_api_original.dll'
if (-not (Test-Path $original)) {
    if ((Get-Sha256 $pops) -ne $StockPopsSha256) {
        throw 'pops_api.dll is not the stock file and no backup exists. Verify the game files in Steam, then run install again.'
    }
    Copy-Item -LiteralPath $pops -Destination $original
}

if (-not $Mode) {
    $answer = Read-Host 'Host the game on this PC, or join a friend? [h/j]'
    $Mode = if ($answer -match '^\s*h') { 'host' } else { 'connect' }
}
if ($Mode -eq 'host') {
    if (Test-Path $ServerConfigPath) {
        Write-Host 'server.conf is there already and stays as it is.'
    } elseif (-not $Access) {
        $answer = Read-Host 'Should players need a password, or can anyone join? [p/o, Enter for password]'
        $Access = if ($answer -match '^\s*o') { 'open' } else { 'password' }
    }
    Initialize-ServerConfig -Open:($Access -eq 'open')
    # The server runs the prison; the host's own game joins it like everyone else.
    $ini = @(Get-ConnectIni "127.0.0.1:$(Get-ServerConfigValue 'listen_port')" (Get-ServerConfigValue 'join_password'))
} else {
    if (-not $Server) { $Server = Read-Host 'Server address (for example 203.0.113.7:27150)' }
    if ($Server -notmatch ':\d+$') { $Server = "$($Server.Trim()):27150" }
    if (-not $PSBoundParameters.ContainsKey('Password')) { $Password = Read-Host 'Join password (just press Enter if the server has none)' }
    $ini = @(Get-ConnectIni $Server $Password)
}
Copy-Item -LiteralPath (Join-Path $PackageRoot 'proxy\pops_api.dll') -Destination $pops -Force
$playerName = Get-SteamPersonaName
if ($playerName) { $ini += "name=$playerName" }
Write-ProxyIni (Join-Path $GameDir 'prisonmp.ini') (@('# Written by PrisonMP install. mode=off plays stock.') + $ini)

if (Test-Path (Join-Path $NuiSource 'prisonmp_nui.exe')) {
    if (Test-Path $NuiTarget) { Remove-Item -LiteralPath $NuiTarget -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $NuiTarget | Out-Null
    Copy-Item -Path (Join-Path $NuiSource '*') -Destination $NuiTarget -Recurse
    $nuiNote = 'HTML pages (NUI): on.'
} elseif (Test-Path (Join-Path $NuiTarget 'prisonmp_nui.exe')) {
    $nuiNote = 'HTML pages (NUI): on (installed earlier).'
} else {
    $nuiNote = 'HTML pages (NUI): off. For servers that use them, unpack the PrisonMP NUI download into this folder and run install again.'
}

Write-Host "PrisonMP installed in $GameDir ($Mode)."
Write-Host $nuiNote
if ($Mode -eq 'host') {
    Write-Host 'Next: run start-server, then launch Prison Architect from Steam. It joins the server''s prison.'
    Write-Host "Friends join with your address and port $(Get-ServerConfigValue 'listen_port') (UDP). $(Get-JoinPasswordText)"
} else {
    Write-Host 'Next: launch Prison Architect from Steam once the host''s server is running.'
}
