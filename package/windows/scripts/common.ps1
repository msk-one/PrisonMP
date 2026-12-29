# Shared helpers for the PrisonMP scripts. Dot-sourced, not run directly.

# Started from a PowerShell 7 window, Windows PowerShell inherits a path to
# modules it cannot load and then misses commands such as Get-FileHash.
$env:PSModulePath = Join-Path $PSHOME 'Modules'

$ExpectedGameSha256 = 'cc460fc435f2af4b1165f32cadde62b7943890ec8c9b2994e9f120830b2de1d9'
$StockPopsSha256 = '62c36635244f50e983be91b313a21f3dd51a406e5cb8e9d5782c76957265ab1b'
$PackageRoot = Split-Path -Parent $PSScriptRoot
$ServerConfigPath = Join-Path $PackageRoot 'server.conf'
# The NUI host (HTML pages for resources) from the -nui.zip, and where the
# proxy looks for it.
$NuiSource = Join-Path $PackageRoot 'prisonmp_nui'
$NuiTarget = Join-Path $env:LOCALAPPDATA 'PrisonMP\nui'

function New-Secret {
    $alphabet = 'abcdefghjkmnpqrstuvwxyz23456789'
    $bytes = New-Object byte[] 16
    [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
    -join ($bytes | ForEach-Object { $alphabet[$_ % $alphabet.Length] })
}

# The value of a key=value line in $Path, or $null.
function Get-SettingValue([string]$Path, [string]$Key) {
    if (-not (Test-Path -LiteralPath $Path)) { return $null }
    foreach ($line in Get-Content -LiteralPath $Path) {
        if ($line -match "^\s*$Key\s*=\s*(.+?)\s*$") { return $Matches[1] }
    }
    return $null
}

function Get-ServerConfigValue([string]$Key) {
    Get-SettingValue $ServerConfigPath $Key
}

# Writes server.conf once: with a fresh join password, or with -Open for anyone
# to join. A public listener needs one of the two, stock_rpc_policy=enforce and
# a world= to play on. The paths are relative to this folder, where start-server
# runs the server, so its name and place do not matter.
function Initialize-ServerConfig([switch]$Open) {
    if (Test-Path $ServerConfigPath) { return }
    New-Item -ItemType Directory -Force -Path (Join-Path $PackageRoot 'logs') | Out-Null
    $access = if ($Open) {
        '# Anyone can join. For a password instead, replace the next line with join_password=YOURPASSWORD.',
        'open_server=1'
    } else {
        '# Players need this password. To let anyone join, replace the next line with open_server=1.',
        "join_password=$(New-Secret)"
    }
    $lines = @(
        'config_version=1',
        'server_name=PrisonMP',
        'listen_host=0.0.0.0',
        'listen_port=27150',
        'max_players=8',
        'mode=standalone'
    ) + $access + @(
        'stock_rpc_policy=enforce',
        '# Seconds between desync probes (0 turns them off). Findings are desync-suspect lines in the log.',
        'sync_check_seconds=15',
        '# Game speed starts at 1x. Change it with "speed 2" or "speed 1" here, in admin-panel.bat or with /speed in chat (command.speed).',
        '# Set to 1 to list this server on hub.prison.mp (needs UDP port 27150 reachable from the internet).',
        'public_listing=0',
        'master_server=hub.prison.mp:27160',
        'log_path=logs\server.log',
        'resource_root=resources',
        '# Optional resources, comma-separated. Samples in the resources folder: quiet_shift (co-op score),',
        '# coop_architect (co-op with speed votes and a status panel), empty_shell (a welcome and house rules to start a mode from),',
        '# admin_tools (chat commands for admins),',
        '# warden_duel (two teams), warden_tablet (an HTML tablet, F6; players with the zip need the NUI download) and',
        '# world_rules (the game speed the server starts with, below) and hello (docs\resource-guide.md).',
        'resources=',
        '# world_rules.speed=1',
        '# Admins (docs\server-admin.md). You, playing on this PC, are an admin of this server: host_admin=1.',
        '# Make others admins with /op PLAYER in the game, or with op PLAYER here on the console.',
        'host_admin=1',
        '# By hand instead: copy a player''s license: identifier from the console''s players list.',
        '# add_ace group.admin command allow',
        '# add_principal identifier.license:PASTE_HERE group.admin',
        '# The admin web panel: open it with admin-panel.bat while the server runs. Keep it on 127.0.0.1;',
        '# for remote use, reach this PC over a VPN or an SSH tunnel.',
        'admin_web=127.0.0.1:40120',
        'admin_token_path=admin.token',
        'identity_path=server.identity',
        'bans_path=bans.txt',
        '# The prison this server runs. Every game joins it, none hosts. The server saves the live prison',
        '# every checkpoint_seconds (default 300) and when it stops, next to the world as .checkpoint;',
        '# a restart continues from that file. Delete it to start over from world=.',
        'world=worlds\default.prison',
        '# The game''s failure conditions are off in this prison: a riot or bankruptcy cannot end it, and a',
        '# prison that had already failed starts playable again. Set to 1 to keep the prison''s own setting.',
        'failure_conditions=0'
    )
    Set-Content -LiteralPath $ServerConfigPath -Value $lines -Encoding ASCII
}

# Sets up server.conf when there is none, and asks what $Access does not say.
function Request-ServerConfig([string]$Access) {
    if (Test-Path $ServerConfigPath) { return }
    if (-not $Access) {
        $answer = Read-Host 'Should players need a password, or can anyone join? [p/o, Enter for password]'
        $Access = if ($answer -match '^\s*o') { 'open' } else { 'password' }
    }
    Initialize-ServerConfig -Open:($Access -eq 'open')
}

# What a player needs to know to get in, for the server window and install.
function Get-JoinPasswordText {
    $password = Get-ServerConfigValue 'join_password'
    if ($password) { "Join password: $password" }
    elseif ((Get-ServerConfigValue 'open_server') -eq '1') { 'No join password: anyone can join.' }
    else { 'No join password in server.conf.' }
}

# The lines of prisonmp.ini that send the game to a server.
function Get-ConnectIni([string]$Server, [string]$Password) {
    'mode=connect'
    "server=$($Server.Trim())"
    if ("$Password".Trim()) { "password=$($Password.Trim())" }
}

function Find-GameDir {
    $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if (-not $steam) { return $null }
    $libraries = @($steam)
    $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
    if (Test-Path $vdf) {
        foreach ($match in Select-String -LiteralPath $vdf -Pattern '"path"\s+"([^"]+)"') {
            $libraries += $match.Matches[0].Groups[1].Value -replace '\\\\', '\'
        }
    }
    foreach ($library in $libraries) {
        $dir = Join-Path $library 'steamapps\common\Prison Architect'
        if (Test-Path (Join-Path $dir 'Prison Architect64.exe')) { return $dir }
    }
    return $null
}

# The Steam persona name of the most recent account in loginusers.vdf, or
# $null.
function Get-SteamPersonaName {
    $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if (-not $steam) { return $null }
    $vdf = Join-Path $steam 'config\loginusers.vdf'
    if (-not (Test-Path $vdf)) { return $null }
    $text = [System.IO.File]::ReadAllText($vdf)
    $first = $null
    foreach ($account in [regex]::Matches($text, '"\d+"\s*\{([^}]*)\}')) {
        $body = $account.Groups[1].Value
        $name = [regex]::Match($body, '"PersonaName"\s+"((?:[^"\\]|\\.)*)"')
        if (-not $name.Success) { continue }
        $value = $name.Groups[1].Value -replace '\\(.)', '$1'
        if ($body -match '"MostRecent"\s+"1"') { return $value }
        if (-not $first) { $first = $value }
    }
    return $first
}

# The name the player picked on the hub or in the launcher, which keeps it in
# launcher.ini, else their Steam name.
function Get-PlayerName([string]$Settings = "$env:LOCALAPPDATA\PrisonMP\launcher.ini") {
    if (Test-Path -LiteralPath $Settings) {
        foreach ($line in [System.IO.File]::ReadAllLines($Settings)) {
            if ($line -match '^name=(.+)$') { return $Matches[1].Trim() }
        }
    }
    return Get-SteamPersonaName
}

# prisonmp.ini as UTF-8 without a byte order mark, so names keep their accents.
function Write-ProxyIni([string]$Path, [string[]]$Lines) {
    [System.IO.File]::WriteAllLines($Path, $Lines, (New-Object System.Text.UTF8Encoding($false)))
}

function Get-Sha256([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

# What the game proxy does when a game leaves a server's world: removes the
# mod folders it placed (they hold a .prisonmp-mod file) and moves the
# player's own folders back from <mods>.prisonmp-own.
function Restore-PlayerMods([string]$ModsDir) {
    if (-not (Test-Path -LiteralPath $ModsDir -PathType Container)) { return }
    Get-ChildItem -LiteralPath $ModsDir -Directory |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName '.prisonmp-mod') -PathType Leaf } |
        ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force }
    $aside = "$ModsDir.prisonmp-own"
    if (-not (Test-Path -LiteralPath $aside -PathType Container)) { return }
    foreach ($folder in Get-ChildItem -LiteralPath $aside) {
        $original = Join-Path $ModsDir $folder.Name
        if (Test-Path -LiteralPath $original) {
            Write-Warning "Your mod $($folder.Name) is still in $aside, because $original exists."
            continue
        }
        Move-Item -LiteralPath $folder.FullName -Destination $original
    }
    if (-not (Get-ChildItem -LiteralPath $aside -Force)) {
        Remove-Item -LiteralPath $aside
    }
}
