# The candidate record is authenticated out of band by the selected build run. The updater's
# signed manifest is authenticated by the pinned key and covers the bytes players install.
function Get-ReleaseHash([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

# One version applies to every package on the signed feed. Never relabel an older Mac build.
function Assert-BastionFeedPlatforms {
    param([Parameter(Mandatory)]$Manifest, [switch]$WindowsOnly)
    if ($WindowsOnly) {
        if ($Manifest.MacApps.Count -ne 0) { throw 'A Windows-only feed cannot contain a macOS package.' }
    } elseif ($Manifest.MacApps.Count -ne 2) {
        throw 'Include both macOS packages or explicitly choose -WindowsOnly for this feed.'
    }
}

function Get-BastionReleaseVersion([string]$Tag) {
    if ($Tag -cnotmatch '\Abastion-v((?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)-bastion\.[1-9][0-9]*)\z') {
        throw 'Use a tag such as bastion-v0.7.4-bastion.6.'
    }
    return $Matches[1]
}

function Get-BastionSetupFileName([string]$Version, [string]$Commit) {
    return "Hailstone-$Version-$($Commit.Substring(0, 8))-Windows-x64-Setup.exe"
}

function Read-BastionManifest([string]$Path, [switch]$Signed) {
    $lines = @(Get-Content -LiteralPath $Path -Encoding utf8)
    if ($lines.Count -lt 3 -or $lines[0] -cne 'hailstone-update 1' -or
        $lines[1] -cnotmatch '\Aversion ([0-9a-z.-]+)\z') {
        throw 'Invalid Bastion update manifest header or version.'
    }
    $version = Get-BastionReleaseVersion "bastion-v$($Matches[1])"
    $packageLines = @($lines | Where-Object { $_ -match '\A\s*package(?:\s|\z)' })
    if ($packageLines.Count -notin 1,3 -or
        $packageLines[0] -cnotmatch '\Apackage windows-x64 core ([1-9][0-9]*) ([0-9a-f]{64}) ([a-z0-9.-]+\.zip)\z') {
        throw 'Expected one Windows x64 core package.'
    }
    $bytes = [long]$Matches[1]
    $sha256 = $Matches[2]
    $file = $Matches[3]
    if ($file -cne "hailstone-$version-windows-x64.zip") { throw 'The package filename must match the release version.' }
    $macApps = @()
    if ($packageLines.Count -eq 3) {
        foreach ($app in Get-BastionMacNames $version) {
            $line = $packageLines[1 + $macApps.Count]
            if ($line -cnotmatch '\Apackage (macos-arm64|macos-x64) app ([1-9][0-9]{0,9}) ([0-9a-f]{64}) ([a-zA-Z0-9.-]+\.zip)\z' -or
                $Matches[1] -cne $app.Platform -or $Matches[4] -cne $app.File -or [long]$Matches[2] -gt 1GB) {
                throw "Invalid $($app.Platform) app package."
            }
            $macApps += [pscustomobject]@{ Platform = $app.Platform; File = $app.File; Size = [long]$Matches[2]; Sha256 = $Matches[3] }
        }
    }
    $runtimeLines = @($lines | Where-Object { $_ -match '\A\s*bastion-runtime-sha256(?:\s|\z)' })
    $runtimeHash = ''
    if ($Signed) {
        if ($runtimeLines.Count -ne 1 -or $runtimeLines[0] -cnotmatch '\Abastion-runtime-sha256 ([0-9a-f]{64})\z') {
            throw 'Expected one valid signed Bastion runtime SHA-256.'
        }
        $runtimeHash = $Matches[1]
    } elseif ($runtimeLines.Count -ne 0) {
        throw 'Only the signer can add the Bastion runtime SHA-256 to the manifest.'
    }

    $setupLines = @($lines | Where-Object { $_ -match '\A\s*bastion-setup(?:\s|\z)' })
    $setup = $null
    if ($setupLines.Count -gt 0) {
        $exactVersion = [regex]::Escape($version)
        if (!$Signed -or $setupLines.Count -ne 1 -or $setupLines[0] -cnotmatch
            "\Abastion-setup ([1-9][0-9]{0,9}) ([0-9a-f]{64}) (Hailstone-$exactVersion-[0-9a-f]{8}-Windows-x64-Setup\.exe)\z") {
            throw 'Expected one valid Bastion Setup record in the signed manifest.'
        }
        $setup = [pscustomobject]@{ Size = [long]$Matches[1]; Sha256 = $Matches[2]; File = $Matches[3] }
        if ($setup.Size -gt 1GB) { throw 'Bastion Setup exceeds 1 GiB.' }
    }
    return [pscustomobject]@{ Version = $version; Size = $bytes; Sha256 = $sha256; File = $file; RuntimeSha256 = $runtimeHash; Setup = $setup; MacApps = $macApps }
}

function Get-BastionMacNames([string]$Version) {
    [pscustomobject]@{ Platform = 'macos-arm64'; File = "Hailstone-$Version-macOS-Apple-Silicon-app.zip" }
    [pscustomobject]@{ Platform = 'macos-x64'; File = "Hailstone-$Version-macOS-Intel-app.zip" }
}

function Assert-ReleaseAsset($Asset, [string]$Directory) {
    $file = Get-Item -LiteralPath (Join-Path $Directory $Asset.File)
    if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
        $file.Length -ne $Asset.Size -or (Get-ReleaseHash $file.FullName) -cne $Asset.Sha256) {
        throw "$($Asset.File) does not match the manifest."
    }
}

function Get-ReleaseRuntimeHash([string]$Package) {
    $archive = [IO.Compression.ZipFile]::OpenRead($Package)
    try {
        $entries = @($archive.Entries | Where-Object FullName -IEQ 'hailstone.exe')
        if ($entries.Count -ne 1 -or $entries[0].FullName -cne 'hailstone.exe') {
            throw 'The Windows ZIP must contain exactly one root-level hailstone.exe.'
        }
        $stream = $entries[0].Open()
        try {
            return (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash.ToLowerInvariant()
        } finally { $stream.Dispose() }
    } finally { $archive.Dispose() }
}
