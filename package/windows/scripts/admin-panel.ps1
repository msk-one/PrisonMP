# Opens the server's admin web panel in the browser, signed in with the
# token from admin.token. The server must be running with admin_web set.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$address = Get-ServerConfigValue 'admin_web'
if (-not $address) {
    Write-Host 'The admin panel is off. Set admin_web=127.0.0.1:40120 in server.conf and restart the server.'
    exit 1
}
$tokenPath = Get-ServerConfigValue 'admin_token_path'
if (-not $tokenPath) { $tokenPath = 'admin.token' }
if (-not [System.IO.Path]::IsPathRooted($tokenPath)) { $tokenPath = Join-Path $PackageRoot $tokenPath }
if (-not (Test-Path -LiteralPath $tokenPath)) {
    Write-Host "No token yet at $tokenPath. Start the server once; it creates the token."
    exit 1
}
$token = (Get-Content -LiteralPath $tokenPath -TotalCount 1).Trim()
$hostName = $address -replace ':\d+$', ''
if ($hostName -eq '0.0.0.0') { $address = $address -replace '^0\.0\.0\.0', '127.0.0.1' }
Start-Process "http://$address/#token=$token"
