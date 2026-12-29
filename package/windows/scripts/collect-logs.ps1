# Puts what a bug report needs into one zip on the Desktop: the logs of the
# newest sessions and a short description of this PC's PrisonMP setup. It
# changes nothing and sends nothing.
#
# The zip is made to be attached to a public issue. Only the files named below
# go in, and before that these come out: addresses, the Windows user name in
# paths, Steam ids, what a server's scripts and pages print, and every line
# that holds a password or key found on this PC. server.log stays out, because it
# has the chat and names of other players.
param([string]$GameDir, [string]$OutputDir)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$SessionCount = 5
# A long session writes tens of megabytes. Its start and its end tell most.
$HeadBytes = 1MB
$TailBytes = 8MB
$GitHubLimit = 25MB
$DataDir = Join-Path $env:LOCALAPPDATA 'PrisonMP'
$LogDir = Join-Path $DataDir 'logs'

function Read-Part($Stream, [long]$Offset, [long]$Count) {
    $bytes = New-Object byte[] $Count
    [void]$Stream.Seek($Offset, [System.IO.SeekOrigin]::Begin)
    $read = 0
    while ($read -lt $Count) {
        $got = $Stream.Read($bytes, $read, $Count - $read)
        if ($got -eq 0) { break }
        $read += $got
    }
    [System.Text.Encoding]::UTF8.GetString($bytes, 0, $read)
}

# Only the lines that start like a log line of this file ($Start). The others
# are the rest of a text that ran over several lines, which can be anything.
function Select-Records([string]$Text, [string]$Start) {
    [regex]::Replace($Text, "(?m)^(?!$Start).*\n?", '')
}

# The text of a log a running game may still be writing. Out of a big one only
# whole lines from its start and its end.
function Read-Log([string]$Path, [string]$Start) {
    $share = [System.IO.FileShare]::ReadWrite -bor [System.IO.FileShare]::Delete
    $stream = New-Object System.IO.FileStream($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, $share)
    try {
        $length = $stream.Length
        if ($length -le $HeadBytes + $TailBytes) { return Select-Records (Read-Part $stream 0 $length) $Start }
        $head = Read-Part $stream 0 $HeadBytes
        $tail = Read-Part $stream ($length - $TailBytes) $TailBytes
    } finally { $stream.Dispose() }
    $left = [math]::Round(($length - $HeadBytes - $TailBytes) / 1MB, 1)
    (Select-Records $head.Substring(0, $head.LastIndexOf([char]10) + 1) $Start) + "[$left MB left out here]" +
        [Environment]::NewLine + (Select-Records $tail.Substring($tail.IndexOf([char]10) + 1) $Start)
}

# Every password and key this PC's PrisonMP files hold.
function Get-Secrets([string]$IniPath) {
    $found = @()
    foreach ($key in 'join_password', 'host_key') { $found += Get-ServerConfigValue $key }
    foreach ($key in 'password', 'host_key') { $found += Get-SettingValue $IniPath $key }
    $files = @(Join-Path $DataDir 'identity.key')
    foreach ($entry in @(@('admin_token_path', 'admin.token'), @('ip_key_path', 'ip.key'), @('identity_path', 'server.identity'))) {
        $path = Get-ServerConfigValue $entry[0]
        if (-not $path) { $path = $entry[1] }
        $files += if ([System.IO.Path]::IsPathRooted($path)) { $path } else { Join-Path $PackageRoot $path }
    }
    foreach ($file in $files) {
        if (Test-Path -LiteralPath $file -PathType Leaf) { $found += "$(Get-Content -LiteralPath $file -TotalCount 1)".Trim() }
    }
    @($found | Where-Object { $_ } | Select-Object -Unique)
}

$script:Addresses = @{}
$script:DroppedLines = 0

# The same address gets the same stand-in in every file of one zip.
function Get-StandIn([string]$Value, [string]$Kind) {
    $key = $Value.ToLowerInvariant()
    if (-not $script:Addresses.ContainsKey($key)) { $script:Addresses[$key] = "<$Kind-$($script:Addresses.Count + 1)>" }
    $script:Addresses[$key]
}

$ReplaceIp = [System.Text.RegularExpressions.MatchEvaluator] {
    param($match)
    $ip = $match.Value
    if ($ip -match '^127\.' -or $ip -eq '0.0.0.0') { return $ip }
    $local = $ip -match '^(10\.|192\.168\.|169\.254\.|172\.(1[6-9]|2\d|3[01])\.|100\.(6[4-9]|[7-9]\d|1[01]\d|12[0-7])\.)'
    Get-StandIn $ip $(if ($local) { 'local-address' } else { 'address' })
}
$ReplaceHost = [System.Text.RegularExpressions.MatchEvaluator] {
    param($match)
    if ($match.Value -in 'localhost', 'hub.prison.mp' -or $match.Value -match '^[\d.]+$') { return $match.Value }
    Get-StandIn $match.Value 'server-name'
}

function Protect-Text([string]$Text, [string[]]$Secrets) {
    foreach ($secret in $Secrets) {
        if (-not $Text.Contains($secret)) { continue }
        $line = '(?m)^.*(?<![A-Za-z0-9])' + [regex]::Escape($secret) + '(?![A-Za-z0-9]).*\n?'
        $script:DroppedLines += [regex]::Matches($Text, $line).Count
        $Text = [regex]::Replace($Text, $line, '')
    }
    $Text = [regex]::Replace($Text, '(?i)(password|host[-_]?key|token)=(?![01]\b)[^\s"&]+', '$1=<removed>')
    # Text that people wrote: what scripts and pages print, the errors they
    # raise, reasons for a kick or ban, a server's own name.
    $written = 'event=resource-log [^\r\n]*?\bmessage=', 'event=resource-client-failed [^\r\n]*?\breason=', 'event=nui-console \d+ ',
        'event=prisonmp-custom-rpc [^\r\n]*?\bvalue=', 'event=enet-server-disconnect reason=(?:19|20) message='
    $Text = [regex]::Replace($Text, "($($written -join '|'))[^\r\n]*", '$1<text>')
    $Text = [regex]::Replace($Text, '(message=The server )[^\r\n]*( is full\.)', '$1<server-name>$2')
    if ($env:USERPROFILE) {
        $separator = '(?:\\x5c|[\\/])+'
        $userDir = ($env:USERPROFILE -split '[\\/]+' | ForEach-Object { [regex]::Escape($_) }) -join $separator
        $Text = [regex]::Replace($Text, "(?i)$userDir", '%USERPROFILE%')
    }
    $Text = [regex]::Replace($Text, '(?i)((?:\\x5c|[\\/])Users(?:\\x5c|[\\/])+)(?:\\x(?!5c)[0-9a-f]{2}|[^\\/\r\n"<>|*?:])+', '$1<user>')
    $Text = [regex]::Replace($Text, '(?<![\d.])(?:(?:25[0-5]|2[0-4]\d|1?\d?\d)\.){3}(?:25[0-5]|2[0-4]\d|1?\d?\d)(?!\.?\d)', $ReplaceIp)
    $Text = [regex]::Replace($Text, '(?i)(?<=\b(?:server|endpoint|host)=)[a-z0-9_-]+(?:\.[a-z0-9_-]+)*', $ReplaceHost)
    $Text = [regex]::Replace($Text, '(?i)(?<=\bserver )[a-z0-9_-]+(?:\.[a-z0-9_-]+)*(?=:\d)', $ReplaceHost)
    $Text = [regex]::Replace($Text, '(?i)(?<=\bcannot resolve |\bcannot send to |\bno reply from )[a-z0-9_-]+(?:\.[a-z0-9_-]+)*', $ReplaceHost)
    [regex]::Replace($Text, '(?<!\d)7656119\d{10}(?!\d)', '<steam-id>')
}

function Get-FileState([string]$Path) {
    if (Test-Path -LiteralPath $Path -PathType Leaf) { Get-Sha256 $Path } else { 'missing' }
}

function Get-SetupInfo([string]$IniPath) {
    $version = Join-Path $PackageRoot 'version.txt'
    "PrisonMP: $(if (Test-Path -LiteralPath $version) { Get-Content -LiteralPath $version -TotalCount 1 } else { 'unknown (no version.txt)' })"
    $windows = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
    if ($windows) { "Windows: $($windows.Caption), build $($windows.BuildNumber), $($windows.OSArchitecture)" }
    else { "Windows: $([Environment]::OSVersion.Version)" }
    "HTML pages (NUI): $(if (Test-Path -LiteralPath (Join-Path $NuiTarget 'prisonmp_nui.exe')) { 'installed' } else { 'not installed' })"
    ''
    if (-not $GameDir) {
        'Game: not found'
    } else {
        "Game folder: $GameDir"
        "Game running now: $(if (Get-Process -Name 'Prison Architect64' -ErrorAction SilentlyContinue) { 'yes' } else { 'no' })"
        $manifest = Join-Path (Split-Path -Parent (Split-Path -Parent $GameDir)) 'appmanifest_233450.acf'
        $build = if (Test-Path -LiteralPath $manifest) { [regex]::Match([System.IO.File]::ReadAllText($manifest), '"buildid"\s+"(\d+)"').Groups[1].Value }
        "Steam build: $(if ($build) { $build } else { 'unknown' })"
        $exe = Get-FileState (Join-Path $GameDir 'Prison Architect64.exe')
        "Prison Architect64.exe: $(if ($exe -eq $ExpectedGameSha256) { 'the supported build' } elseif ($exe -eq 'missing') { 'missing' } else { 'NOT the supported build' }) ($exe)"
        $dll = Get-FileState (Join-Path $GameDir 'pops_api.dll')
        $bundled = Get-FileState (Join-Path $PackageRoot 'proxy\pops_api.dll')
        $kind = if ($dll -eq 'missing') { 'missing' } elseif ($dll -eq $StockPopsSha256) { 'the stock file, PrisonMP is not installed' }
            elseif ($dll -eq $bundled) { 'PrisonMP, from this folder' } else { 'neither the stock file nor the PrisonMP in this folder' }
        "pops_api.dll: $kind ($dll)"
        $backup = Get-FileState (Join-Path $GameDir 'pops_api_original.dll')
        "pops_api_original.dll: $(if ($backup -eq $StockPopsSha256) { 'the stock file' } elseif ($backup -eq 'missing') { 'missing' } else { 'NOT the stock file' })"
        if (Test-Path -LiteralPath $IniPath) {
            "prisonmp.ini: mode=$(Get-SettingValue $IniPath 'mode') server=$(Get-SettingValue $IniPath 'server') password $(if (Get-SettingValue $IniPath 'password') { 'set' } else { 'not set' })"
        } else { 'prisonmp.ini: none' }
    }
    ''
    if (Test-Path -LiteralPath $ServerConfigPath) {
        'server.conf in this folder (these settings only):'
        foreach ($key in 'listen_host', 'listen_port', 'max_players', 'open_server', 'public_listing', 'stock_rpc_policy', 'sync_check_seconds',
            'checkpoint_seconds', 'failure_conditions', 'resources', 'mods') {
            $value = Get-ServerConfigValue $key
            if ($value) { "  $key=$value" }
        }
        "  world $(if (Get-ServerConfigValue 'world') { 'set' } else { 'NOT set' })"
        "  join_password $(if (Get-ServerConfigValue 'join_password') { 'set' } else { 'NOT set' })"
    } else { 'server.conf: none in this folder' }
    ''
}

if (-not $GameDir) {
    $saved = Get-SettingValue (Join-Path $DataDir 'launcher.ini') 'game_dir'
    $GameDir = if ($saved -and (Test-Path -LiteralPath (Join-Path $saved 'Prison Architect64.exe'))) { $saved } else { Find-GameDir }
}
if (-not $OutputDir) { $OutputDir = [Environment]::GetFolderPath('Desktop') }
if (-not $OutputDir -or -not (Test-Path -LiteralPath $OutputDir)) { $OutputDir = $PackageRoot }
$iniPath = Join-Path $(if ($GameDir) { $GameDir } else { $PackageRoot }) 'prisonmp.ini'
$secrets = Get-Secrets $iniPath

$name = "PrisonMP-logs-$(Get-Date -Format 'yyyyMMdd-HHmmss')"
$stage = Join-Path ([System.IO.Path]::GetTempPath()) "$name-$PID"
$zip = Join-Path $OutputDir "$name.zip"
$utf8 = New-Object System.Text.UTF8Encoding($false)
New-Item -ItemType Directory -Force -Path $stage | Out-Null
try {
    Write-Host 'Collecting the PrisonMP logs of your last sessions...'
    $info = @(Get-SetupInfo $iniPath)
    $logs = @()
    if (Test-Path -LiteralPath $LogDir) {
        # The name, how many of the newest, and how each of its lines starts.
        foreach ($group in @(@('^launcher\.log$', 1, '\d{4}-\d\d-\d\d '), @('^installer\.log$', 1, '\d{4}-\d\d-\d\d '), @('^prisonmp-\d+\.log$', $SessionCount, 'ts=\d{4}-'),
                @('^nui-host-\d+\.log$', $SessionCount, '\[\d+:'))) {
            $logs += @(Get-ChildItem -LiteralPath $LogDir -File | Where-Object { $_.Name -match $group[0] } |
                Sort-Object LastWriteTime -Descending | Select-Object -First $group[1] |
                Add-Member -NotePropertyName LineStart -NotePropertyValue $group[2] -PassThru)
        }
    }
    $info += if ($logs) { 'Logs in this zip (UTC time of the last line, size on disk):' } else { 'Logs: none found. PrisonMP has not run for this Windows user.' }
    foreach ($log in $logs) {
        $note = ''
        try { [System.IO.File]::WriteAllText((Join-Path $stage $log.Name), (Protect-Text (Read-Log $log.FullName $log.LineStart) $secrets), $utf8) }
        catch { $note = ", could not be read: $($_.Exception.Message)" }
        $info += "  $($log.Name): $($log.LastWriteTimeUtc.ToString('yyyy-MM-dd HH:mm:ss')), $([math]::Ceiling($log.Length / 1KB)) KB$note"
    }
    if ($script:DroppedLines) { $info += "Lines left out because they held a password or key: $($script:DroppedLines)" }
    $text = Protect-Text (($info -join [Environment]::NewLine) + [Environment]::NewLine) $secrets
    [System.IO.File]::WriteAllText((Join-Path $stage 'info.txt'), $text, $utf8)
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -Force
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host ''
Write-Host "Done: $zip"
Write-Host 'Passwords, keys, addresses and your Windows user name are taken out. Nothing was sent anywhere:'
Write-Host 'open the zip to see what is in it, then attach it to your report at'
Write-Host 'https://github.com/msk-one/PrisonMP/issues/new/choose'
if ((Get-Item -LiteralPath $zip).Length -gt $GitHubLimit) {
    Write-Warning 'This file is over 25 MB, the most GitHub takes. Delete the biggest log inside it before you attach it.'
}
