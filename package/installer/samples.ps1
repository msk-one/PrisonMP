# Lists the samples and the default prison in $Package with their SHA-256, after
# those of the releases whose installers brought no such list. By this list an
# installer tells a file that came with a release from one its owner changed.
# package.ps1 runs it before ISCC.
param([Parameter(Mandatory = $true)][string]$Package, [Parameter(Mandatory = $true)][string]$Out)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $Package).ProviderPath.TrimEnd('\')
$lines = @(Get-Content -LiteralPath (Join-Path $PSScriptRoot 'released-samples.txt'))
$lines += Get-ChildItem -LiteralPath "$root\resources", "$root\worlds" -Recurse -File | ForEach-Object {
    "$((Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLower()) $($_.FullName.Substring($root.Length + 1))"
}
Set-Content -LiteralPath $Out -Encoding ASCII -Value ($lines | Select-Object -Unique)
