# Downloads the pinned CEF binary distribution the NUI host builds against
# (prisonmp_nui.exe) and checks its SHA-1 from the CEF build index.
#   powershell -File tools/fetch_cef.ps1 [-Destination <dir>]
# Then configure a separate x64 build:
#   cmake -S . -B build-nui -A x64 -DPRISONMP_CEF_ROOT=<printed path>
#   cmake --build build-nui --config Release --target prisonmp_nui
param([string]$Destination = (Join-Path $PSScriptRoot '..\third_party\cef'))

$ErrorActionPreference = 'Stop'
$name = 'cef_binary_156.0.34+g69a489b+chromium-156.0.8078.129_windows64_minimal'
$sha1 = 'e349d652bb2762df551f9b67535475ec89947841'
$url = 'https://cef-builds.spotifycdn.com/' + ($name -replace '\+', '%2B') + '.tar.xz'

New-Item -ItemType Directory -Force -Path $Destination | Out-Null
$archive = Join-Path $Destination ($name + '.tar.xz')
$root = Join-Path $Destination $name
if (-not (Test-Path (Join-Path $root 'cmake\FindCEF.cmake'))) {
    if (-not (Test-Path $archive)) {
        Write-Host "Downloading $name"
        # Windows' own curl: Invoke-WebRequest can stall for many minutes on
        # an archive this size. A transfer under 100 KB/s for a minute fails.
        $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
        & $curl --fail --location --silent --show-error --retry 3 --speed-limit 102400 --speed-time 60 --output $archive $url
        if ($LASTEXITCODE -ne 0) {
            Remove-Item -ErrorAction SilentlyContinue $archive
            throw "curl failed to download the CEF archive ($LASTEXITCODE)"
        }
    }
    $actual = (Get-FileHash -Algorithm SHA1 $archive).Hash.ToLowerInvariant()
    if ($actual -ne $sha1) {
        Remove-Item $archive
        throw "CEF archive SHA-1 $actual does not match $sha1"
    }
    # Windows' own tar. A GNU tar earlier on PATH reads the drive letter as a
    # remote host and fails.
    $tar = Join-Path $env:SystemRoot 'System32\tar.exe'
    & $tar -xJf $archive -C $Destination
    if ($LASTEXITCODE -ne 0) { throw 'tar failed to unpack the CEF archive' }
}
# CEF's paths contain '+', which some tools mishandle; print a plain one.
(Resolve-Path $root).Path
