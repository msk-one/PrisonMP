# The two signing passes of a release, run by .github/workflows/build.yml around
# tools/package.ps1. SignPath signs what a pass puts into out/signing/unsigned
# and returns it in out/signing/signed:
#   binaries   before packaging: our four binaries and the uninstaller
#   installer  after packaging: the installer
# collect fills the folder, restore puts the signed files back where the build
# left them. With -Release a signature must also be valid and SignPath
# Foundation's; a test certificate is not trusted by the runner.
param(
    [Parameter(Mandatory)][ValidateSet('collect', 'restore')][string]$Action,
    [Parameter(Mandatory)][ValidateSet('binaries', 'installer')][string]$Pass,
    [Parameter(Mandatory)][string]$Name,
    [switch]$Release
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$signing = Join-Path $root 'out\signing'
$unsigned = Join-Path $signing 'unsigned'
$signed = Join-Path $signing 'signed'
$uninstaller = Join-Path $signing 'uninstaller'

# The name SignPath sees, and the file it stands for.
function Get-Files {
    if ($Pass -eq 'installer') {
        $setup = $Name -replace '^PrisonMP-(.+?)(-windows-x64)?$', 'PrisonMP-Setup-$1'
        return @{ "$setup.exe" = "$root\out\$setup.exe" }
    }
    $stub = @(Get-ChildItem -LiteralPath $uninstaller -Filter 'uninst-*.e32')
    if ($stub.Count -ne 1) { throw "expected one uninstaller in $uninstaller, found $($stub.Count)" }
    return @{
        'prisonmp_launcher.exe' = "$root\build\bin\Release\prisonmp_launcher.exe"
        'prisonmp_server.exe' = "$root\build\bin\Release\prisonmp_server.exe"
        'pops_api.dll' = "$root\build\bin\Release\pops_api.dll"
        'prisonmp_nui.exe' = "$root\build-nui\bin\Release\nui\prisonmp_nui.exe"
        'uninstaller.exe' = $stub[0].FullName
    }
}

foreach ($folder in $unsigned, $signed) {
    if ($Action -eq 'collect' -and (Test-Path -LiteralPath $folder)) { Remove-Item -Recurse -Force $folder }
}

if ($Action -eq 'collect') {
    if ($Pass -eq 'binaries') {
        if (Test-Path -LiteralPath $uninstaller) { Remove-Item -Recurse -Force $uninstaller }
        New-Item -ItemType Directory -Force -Path $uninstaller | Out-Null
        # Inno Setup writes its unsigned uninstaller and stops there, so this
        # packaging run is meant to fail. The file is the proof it got that far.
        $why = 'package.ps1 did not stop'
        try { & "$PSScriptRoot\package.ps1" -Name $Name -RequireNui -RequireInstaller -UninstallerDir $uninstaller } catch { $why = "$_" }
        if (-not (Get-ChildItem -LiteralPath $uninstaller -Filter 'uninst-*.e32')) { throw "no uninstaller to sign: $why" }
        # The expected failure must not become this step's exit code.
        $global:LASTEXITCODE = 0
    }
    New-Item -ItemType Directory -Force -Path $unsigned | Out-Null
    $files = Get-Files
    foreach ($file in $files.Keys) { Copy-Item -LiteralPath $files[$file] (Join-Path $unsigned $file) }
    # SignPath compares each file's product name and version with the artifact
    # configuration as whole strings, and Inno Setup pads its own to a fixed
    # width. The same comparison, before a request waits for approval.
    $config = [xml](Get-Content -LiteralPath "$root\.signpath\artifact-configurations\$Pass.xml" -Raw)
    $version = (Select-String -Path "$root\CMakeLists.txt" -Pattern '^project\(PrisonMP VERSION (\d+\.\d+\.\d+) ').Matches[0].Groups[1].Value
    $rules = @($config.SelectNodes("//*[local-name()='include' or local-name()='pe-file']"))
    foreach ($file in $files.Keys) {
        $rule = $rules | Where-Object { $file -like $_.path } | Select-Object -First 1
        if (-not $rule) { throw "$Pass.xml has no rule for $file" }
        if ($rule.LocalName -eq 'include') { $rule = $rule.ParentNode }
        $info = (Get-Item -LiteralPath (Join-Path $unsigned $file)).VersionInfo
        if ($info.ProductName -cne $rule.GetAttribute('product-name') -or
            $info.ProductVersion -cne $rule.GetAttribute('product-version').Replace('${version}', $version)) {
            throw "$file is stamped '$($info.ProductName)' '$($info.ProductVersion)', which $Pass.xml does not allow (change it here and in SignPath)"
        }
    }
} else {
    $files = Get-Files
    foreach ($file in $files.Keys) {
        $from = Join-Path $signed $file
        $signature = Get-AuthenticodeSignature -LiteralPath $from
        if (-not $signature.SignerCertificate) { throw "$file came back without a signature" }
        if ($Release -and ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'CN="?SignPath Foundation')) {
            throw "$file is not validly signed by SignPath Foundation: $($signature.Status), $($signature.SignerCertificate.Subject)"
        }
        Copy-Item -LiteralPath $from $files[$file] -Force
        Write-Host "signed: $file, $($signature.SignerCertificate.Subject)"
    }
}
