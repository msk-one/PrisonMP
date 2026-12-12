# Restores the stock pops_api.dll, removes prisonmp.ini and turns off
# prisonmp:// links.
param([string]$GameDir)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

if (-not $GameDir) { $GameDir = Find-GameDir }
if (-not $GameDir) { throw 'Prison Architect not found. Run uninstall again with -GameDir "<game folder>".' }
$original = Join-Path $GameDir 'pops_api_original.dll'
if (Test-Path $original) {
    Copy-Item -LiteralPath $original -Destination (Join-Path $GameDir 'pops_api.dll') -Force
    Remove-Item -LiteralPath $original
}
Remove-Item -LiteralPath (Join-Path $GameDir 'prisonmp.ini') -ErrorAction SilentlyContinue
Remove-Item -LiteralPath 'HKCU:\Software\Classes\prisonmp' -Recurse -ErrorAction SilentlyContinue
foreach ($folder in 'nui', 'nui-cache', 'nui-files') {
    Remove-Item -LiteralPath (Join-Path $env:LOCALAPPDATA "PrisonMP\$folder") -Recurse -Force -ErrorAction SilentlyContinue
}
if ((Get-Sha256 (Join-Path $GameDir 'pops_api.dll')) -ne $StockPopsSha256) {
    Write-Warning 'pops_api.dll still differs from stock. Verify the game files in Steam.'
} else {
    Write-Host "Stock Prison Architect restored in $GameDir."
}
