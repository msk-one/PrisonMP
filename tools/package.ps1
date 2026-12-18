# Builds out/<name>.zip for Windows from a Release build. Run from the
# repository root after cmake --build build --config Release.
#   tools/package.ps1 [-Name PrisonMP-v0.1.0-windows-x64]
param([string]$Name)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Name) { $Name = "PrisonMP-$((git -C $root rev-parse --short HEAD).Trim())" }
$stage = Join-Path $root "out\$Name"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path "$stage\bin", "$stage\proxy", "$stage\resources" | Out-Null
Copy-Item "$root\build\bin\Release\prisonmp_server.exe" "$stage\bin\"
Copy-Item "$root\build\bin\Release\pops_api.dll" "$stage\proxy\"
Copy-Item "$root\build\bin\Release\prisonmp_launcher.exe" "$stage\PrisonMP Launcher.exe"
foreach ($resource in 'hello', 'world_rules', 'quiet_shift', 'warden_duel', 'warden_tablet') {
    Copy-Item -Recurse "$root\resources\$resource" "$stage\resources\"
}
New-Item -ItemType Directory -Force -Path "$stage\docs" | Out-Null
foreach ($doc in 'hosting.md', 'server-admin.md', 'mods.md', 'security.md', 'resource-guide.md', 'resource-api.md') {
    Copy-Item "$root\docs\$doc" "$stage\docs\"
}
Copy-Item -Recurse "$root\worlds" "$stage\"
Copy-Item -Recurse "$root\package\windows\*" $stage
# SECURITY.md goes along because docs/security.md links to it.
foreach ($file in 'LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md', 'SECURITY.md', 'server.conf.example') {
    Copy-Item (Join-Path $root $file) $stage
}
# The NUI host is its own download (about 175 MB zipped, 360 MB unpacked): a
# prisonmp_nui folder that players unpack into the PrisonMP folder. install
# and the launcher copy it to %LOCALAPPDATA%\PrisonMP\nui for the proxy.
$nui = "$root\build-nui\bin\Release\nui"
if (Test-Path "$nui\prisonmp_nui.exe") {
    $nuiStage = Join-Path $root "out\$Name-nui\prisonmp_nui"
    if (Test-Path (Split-Path -Parent $nuiStage)) { Remove-Item -Recurse -Force (Split-Path -Parent $nuiStage) }
    New-Item -ItemType Directory -Force -Path $nuiStage | Out-Null
    Copy-Item -Recurse "$nui\*" $nuiStage
    # Chromium falls back to en-US for any other language; the rest is 50 MB.
    Get-ChildItem "$nuiStage\locales" -File | Where-Object { $_.Name -notlike 'en-US*' } | Remove-Item -Force
    $cefRoot = (Get-Content "$root\build-nui\CMakeCache.txt" | Where-Object { $_ -like 'PRISONMP_CEF_ROOT:*' }) -replace '^[^=]*=', ''
    if ($cefRoot -and (Test-Path "$cefRoot\CREDITS.html")) { Copy-Item "$cefRoot\CREDITS.html" $nuiStage }
    if ($cefRoot -and (Test-Path "$cefRoot\LICENSE.txt")) { Copy-Item "$cefRoot\LICENSE.txt" "$nuiStage\CEF_LICENSE.txt" }
    $nuiZip = Join-Path $root "out\$Name-nui.zip"
    if (Test-Path $nuiZip) { Remove-Item -Force $nuiZip }
    Compress-Archive -Path $nuiStage -DestinationPath $nuiZip
    Write-Host $nuiZip
}
$zip = Join-Path $root "out\$Name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path $stage -DestinationPath $zip
Write-Host $zip
