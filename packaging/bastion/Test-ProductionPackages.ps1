#requires -Version 7.0
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'ReleaseFiles.ps1')
$file = [IO.Path]::GetTempFileName()
$version = '0.7.8-bastion.3'
$sha = 'a' * 64
$header = @('hailstone-update 1', "version $version", "package windows-x64 core 1 $sha hailstone-$version-windows-x64.zip")
$arm = "package macos-arm64 app 21 $sha Hailstone-$version-macOS-Apple-Silicon-app.zip"
$intel = "package macos-x64 app 42 $sha Hailstone-$version-macOS-Intel-app.zip"
function Assert-InvalidManifest([string[]]$Lines) {
    $Lines | Set-Content -LiteralPath $file
    try { $null = Read-BastionManifest $file } catch { return }
    throw "Invalid manifest accepted: $Lines"
}
try {
    $header | Set-Content -LiteralPath $file
    if ((Read-BastionManifest $file).MacApps.Count -ne 0) { throw 'Legacy package regression.' }
    $header + $arm + $intel | Set-Content -LiteralPath $file
    $result = Read-BastionManifest $file
    if ($result.MacApps.Count -ne 2 -or $result.Size -ne 1 -or $result.MacApps[0].Size -ne 21 -or
        $result.MacApps[1].Size -ne 42) { throw 'Package regression.' }
    $header | Set-Content -LiteralPath $file
    $windows = Read-BastionManifest $file
    Assert-BastionFeedPlatforms -Manifest $windows -WindowsOnly
    Assert-BastionFeedPlatforms -Manifest $result
    $rejected = 0
    try { Assert-BastionFeedPlatforms -Manifest $windows } catch { $rejected++ }
    try { Assert-BastionFeedPlatforms -Manifest $result -WindowsOnly } catch { $rejected++ }
    if ($rejected -ne 2) { throw 'Unintended platform selection was accepted.' }
    Assert-InvalidManifest ($header + $arm)
    Assert-InvalidManifest ($header + $arm + $arm)
    Assert-InvalidManifest ($header + $arm + $intel.Replace('Intel','Apple-Silicon'))
    Assert-InvalidManifest ($header + $arm + $intel.Replace('42 ', '0 '))
    Assert-InvalidManifest ($header + $arm + $intel.Replace($sha,'invalid'))
    Assert-InvalidManifest ($header + $arm + $intel.Replace('app ', 'core '))
    Assert-InvalidManifest ($header + $arm + $intel.Replace($version,'0.7.8-bastion.2'))
    Assert-InvalidManifest ($header + $arm + $intel + $intel)
    Write-Host 'Production package checks passed.'
} finally {
    [IO.File]::Delete($file)
}
