#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$WindowsCandidate,
    [Parameter(Mandatory)][string]$AppleSiliconApp,
    [Parameter(Mandatory)][string]$IntelApp,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{64}$')][string]$AppleSiliconSha256,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{64}$')][string]$IntelSha256,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{40}$')][string]$ExpectedCommit,
    [Parameter(Mandatory)][string]$ExpectedTag,
    [Parameter(Mandatory)][string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'ReleaseFiles.ps1')
$version = Get-BastionReleaseVersion $ExpectedTag
$inDir = (Resolve-Path -LiteralPath $WindowsCandidate).ProviderPath
$inputFile = Join-Path $inDir 'release-input.json'
$record = Get-Content -LiteralPath $inputFile -Raw | ConvertFrom-Json -AsHashtable
$manifestPath = Join-Path $inDir 'hailstone-update.txt'
$manifest = Read-BastionManifest $manifestPath
$lines = @(Get-Content -LiteralPath $manifestPath)
$setup = Get-BastionSetupFileName $version $ExpectedCommit
$required = @($setup, $manifest.File, "Hailstone-$version-Source.zip", 'bastion-update-key.pub',
    'hailstone-update-helper-windows-x64.zip', 'hailstone-update.txt')
if ($record.tag -cne $ExpectedTag -or $record.version -cne $version -or $record.commit -cne $ExpectedCommit -or
    $manifest.Version -cne $version -or $lines.Count -ne 4 -or $manifest.MacApps.Count -ne 0 -or
    $lines[2] -cne "notes https://github.com/fryguy503/hailstone-client/releases/tag/$ExpectedTag" -or
    @(Compare-Object $required @($record.files.Keys) -CaseSensitive).Count -or
    (Get-ReleaseRuntimeHash (Join-Path $inDir $manifest.File)) -cne $record.runtimeSha256) {
    throw 'Invalid Windows candidate for this release.'
}
Assert-ReleaseAsset $manifest $inDir
foreach ($name in $required) {
    if ((Get-ReleaseHash (Join-Path $inDir $name)) -cne $record.files[$name]) { throw "Changed Windows input $name." }
}
$apps = @(Get-BastionMacNames $version)
$paths = @($AppleSiliconApp, $IntelApp)
$hashes = @($AppleSiliconSha256, $IntelSha256)
$record.windowsReleaseInputSha256 = Get-ReleaseHash $inputFile
for ($i = 0; $i -lt 2; $i++) {
    $app = $apps[$i]
    $file = Get-Item -LiteralPath $paths[$i]
    if ($file.Name -cne $app.File -or $file.PSIsContainer -or $file.Attributes -band [IO.FileAttributes]::ReparsePoint -or
        $file.Length -lt 1 -or $file.Length -gt 1GB -or (Get-ReleaseHash $file.FullName) -cne $hashes[$i]) {
        throw "Unapproved $($app.Platform) archive."
    }
    $zip = [IO.Compression.ZipFile]::OpenRead($file.FullName)
    try {
        $plists = @($zip.Entries | Where-Object FullName -CEQ 'Hailstone.app/Contents/Info.plist')
        if ($plists.Count -ne 1 -or $plists[0].Length -gt 1MB) { throw 'Expected one application Info.plist.' }
        $reader = [IO.StreamReader]::new($plists[0].Open())
        try { $xml = $reader.ReadToEnd() } finally { $reader.Dispose() }
        $plist = [xml]::new()
        $plist.XmlResolver = $null
        $plist.LoadXml($xml)
        foreach ($key in 'HailstoneReleaseVersion','HailstoneSourceRevision') {
            $values = $plist.SelectNodes("/plist/dict/key[.='$key']/following-sibling::*[1][self::string]")
            $expected = if ($key -eq 'HailstoneReleaseVersion') { $version } else { $ExpectedCommit }
            if ($values.Count -ne 1 -or $values[0].InnerText -cne $expected) { throw "Wrong $key in $($app.File)." }
        }
    } finally { $zip.Dispose() }
    $record.files[$app.File] = $hashes[$i]
    $lines += "package $($app.Platform) app $($file.Length) $($hashes[$i]) $($app.File)"
}
$out = (New-Item -ItemType Directory -Path $OutputDirectory).FullName
foreach ($name in $required) {
    if ($name -cne 'hailstone-update.txt') { Copy-Item -LiteralPath (Join-Path $inDir $name) -Destination $out }
}
foreach ($file in $paths) { Copy-Item -LiteralPath $file -Destination $out }
$unsigned = Join-Path $out 'hailstone-update.txt'
[IO.File]::WriteAllText($unsigned, ($lines -join "`n") + "`n")
$record.files['hailstone-update.txt'] = Get-ReleaseHash $unsigned
$combined = Read-BastionManifest $unsigned
foreach ($app in $combined.MacApps) { Assert-ReleaseAsset $app $out }
$checksums = foreach ($entry in $record.files.GetEnumerator()) {
    if ((Get-ReleaseHash (Join-Path $out $entry.Key)) -cne $entry.Value) { throw 'Candidate file changed during copy.' }
    "$($entry.Value)  $($entry.Key)"
}
$checksums | Set-Content -LiteralPath (Join-Path $out 'SHA256SUMS') -Encoding ascii
$record | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $out 'release-input.json') -Encoding utf8
Write-Output $out
