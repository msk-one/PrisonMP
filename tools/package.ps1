# Builds out/<name>.zip for Windows from a Release build. When build-nui has the
# NUI host it also builds out/<name>-nui.zip and, with Inno Setup 6 installed,
# the installer: out/PrisonMP-Setup-v0.1.2.exe for the name below. Run from the
# repository root after cmake --build build --config Release.
#   tools/package.ps1 [-Name PrisonMP-v0.1.2-windows-x64] [-RequireNui] [-RequireInstaller]
# -UninstallerDir holds the uninstaller signed on its own (tools/signing.ps1).
# They hold only listed files: tracked repository files and the build outputs
# named below, never what a run left behind (logs, saved state).
param([string]$Name, [switch]$RequireNui, [switch]$RequireInstaller, [string]$UninstallerDir)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Name) { $Name = "PrisonMP-$((git -C $root rev-parse --short HEAD).Trim())" }

# Copies the files git tracks under $path (relative to the root) into
# $destination, keeping their layout below $path.
function Copy-Tracked([string]$path, [string]$destination) {
    $files = @(git -C $root -c core.quotepath=off ls-files -- $path)
    if ($LASTEXITCODE -ne 0 -or $files.Count -eq 0) { throw "git tracks no files under $path" }
    foreach ($file in $files) {
        $target = Join-Path $destination $file.Substring($path.Length).TrimStart('/')
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target) | Out-Null
        Copy-Item -LiteralPath (Join-Path $root $file) $target
    }
}

$stage = Join-Path $root "out\$Name"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path "$stage\bin", "$stage\proxy", "$stage\resources" | Out-Null
Copy-Item "$root\build\bin\Release\prisonmp_server.exe" "$stage\bin\"
Copy-Item "$root\build\bin\Release\pops_api.dll" "$stage\proxy\"
Copy-Item "$root\build\bin\Release\prisonmp_launcher.exe" "$stage\PrisonMP Launcher.exe"
foreach ($resource in 'hello', 'world_rules', 'quiet_shift', 'warden_duel', 'warden_tablet') {
    Copy-Tracked "resources/$resource" "$stage\resources\$resource"
}
New-Item -ItemType Directory -Force -Path "$stage\docs" | Out-Null
foreach ($doc in 'troubleshooting.md', 'hosting.md', 'server-admin.md', 'mods.md', 'security.md', 'resource-guide.md', 'resource-api.md') {
    Copy-Item "$root\docs\$doc" "$stage\docs\"
}
Copy-Tracked 'worlds' "$stage\worlds"
Copy-Tracked 'package/windows' $stage
# SECURITY.md goes along because docs/security.md links to it.
foreach ($file in 'LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md', 'SECURITY.md', 'server.conf.example') {
    Copy-Item (Join-Path $root $file) $stage
}
# collect-logs.bat puts this line in its report.
$version = (Select-String -Path "$root\CMakeLists.txt" -Pattern '^project\(PrisonMP VERSION (\d+\.\d+\.\d+) ').Matches[0].Groups[1].Value
Set-Content -LiteralPath "$stage\version.txt" -Encoding ASCII -Value "$version ($((git -C $root rev-parse --short HEAD).Trim()))"
# Code signing requires the product name and version on every binary of ours.
function Assert-Stamped([string]$path) {
    $info = (Get-Item -LiteralPath $path).VersionInfo
    if ($info.ProductName -cne 'PrisonMP' -or $info.ProductVersion -cne $version) { throw "$path is not stamped PrisonMP $version (rebuild it)" }
}
foreach ($binary in 'bin\prisonmp_server.exe', 'proxy\pops_api.dll', 'PrisonMP Launcher.exe') { Assert-Stamped "$stage\$binary" }
# The NUI host is its own download (about 175 MB zipped, 360 MB unpacked): a
# prisonmp_nui folder that players unpack into the PrisonMP folder. install
# and the launcher copy it to %LOCALAPPDATA%\PrisonMP\nui for the proxy.
$nui = "$root\build-nui\bin\Release\nui"
if (Test-Path "$nui\prisonmp_nui.exe") {
    $cefRoot = (Get-Content "$root\build-nui\CMakeCache.txt" | Where-Object { $_ -like 'PRISONMP_CEF_ROOT:*' }) -replace '^[^=]*=', ''
    if (-not $cefRoot -or -not (Test-Path "$cefRoot\cmake\FindCEF.cmake")) { throw "build-nui names no CEF distribution (PRISONMP_CEF_ROOT)" }
    $nuiStage = Join-Path $root "out\$Name-nui\prisonmp_nui"
    if (Test-Path (Split-Path -Parent $nuiStage)) { Remove-Item -Recurse -Force (Split-Path -Parent $nuiStage) }
    New-Item -ItemType Directory -Force -Path "$nuiStage\locales" | Out-Null
    # The host and the CEF runtime files the build copied next to it: every
    # file of the distribution's Release and Resources folders that is there.
    $names = @('prisonmp_nui.exe') + @(Get-ChildItem "$cefRoot\Release", "$cefRoot\Resources" -File | ForEach-Object { $_.Name })
    foreach ($file in $names) {
        if (Test-Path -LiteralPath "$nui\$file") { Copy-Item -LiteralPath "$nui\$file" $nuiStage }
    }
    if (-not (Test-Path "$nuiStage\libcef.dll")) { throw "build-nui has no CEF runtime next to prisonmp_nui.exe" }
    Assert-Stamped "$nuiStage\prisonmp_nui.exe"
    # Chromium falls back to en-US for any other language; the rest is 50 MB.
    Copy-Item "$nui\locales\en-US*.pak" "$nuiStage\locales"
    Copy-Item "$cefRoot\CREDITS.html" $nuiStage
    Copy-Item "$cefRoot\LICENSE.txt" "$nuiStage\CEF_LICENSE.txt"
    foreach ($file in 'LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md') { Copy-Item (Join-Path $root $file) $nuiStage }
    $nuiZip = Join-Path $root "out\$Name-nui.zip"
    if (Test-Path $nuiZip) { Remove-Item -Force $nuiZip }
    Compress-Archive -Path $nuiStage -DestinationPath $nuiZip
    Write-Host $nuiZip
} elseif ($RequireNui -or $RequireInstaller) {
    throw "no NUI host in build-nui (tools/fetch_cef.ps1, then build prisonmp_nui)"
}
# The installer holds the files of both zips, so it needs the NUI host too.
$iscc = @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if ($iscc -and (Test-Path "$nui\prisonmp_nui.exe")) {
    $setup = $Name -replace '^PrisonMP-(.+?)(-windows-x64)?$', 'PrisonMP-Setup-$1'
    $defines = @("/DVersion=$version", "/DPackage=$stage", "/DNui=$nuiStage")
    if ($UninstallerDir) { $defines += "/DSignedUninstallerDir=$UninstallerDir" }
    & $iscc /Qp $defines "/O$(Join-Path $root 'out')" "/F$setup" "$root\package\installer\PrisonMP.iss"
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }
    Write-Host (Join-Path $root "out\$setup.exe")
} elseif ($RequireInstaller) {
    throw "no Inno Setup 6 on this PC (https://jrsoftware.org/isinfo.php)"
}
$zip = Join-Path $root "out\$Name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path $stage -DestinationPath $zip
Write-Host $zip
