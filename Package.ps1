#requires -Version 5.1
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^v[0-9]+\.[0-9]+\.[0-9]+$')][string]$Version,
    [string]$VsRoot = '',
    [string]$BackendArchive = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'FpsUnlock.Core.ps1')
$archiveName = "mod-$($script:BackendRelease.version).zip"
if (!$BackendArchive) { $BackendArchive = Join-Path $PSScriptRoot "cache\$archiveName" }
if ((Get-FileHash -LiteralPath $BackendArchive -Algorithm SHA256).Hash -ne $script:BackendRelease.sha256) {
    throw 'Backend archive does not match the pinned release.'
}
$artifacts = Join-Path $PSScriptRoot 'work\releases'
$name = "genshin-fps-unlimiter-$Version-win-x64.zip"
$zip = Join-Path $artifacts $name
if ((Test-Path -LiteralPath $zip) -or (Test-Path -LiteralPath "$zip.sha256")) { throw "Release exists: $name" }

# Build separately so an active game overlay and earlier build output stay untouched.
$dir = Join-Path $artifacts ('build-' + [Guid]::NewGuid().ToString('N'))
$stage = Join-Path $dir 'package'
foreach ($sub in 'work\external','cache','licenses') {
    New-Item -ItemType Directory -Path (Join-Path $stage $sub) -Force | Out-Null
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'external') -Destination $dir -Recurse
& (Join-Path $dir 'external\Build.ps1') -VsRoot $VsRoot
# Allowlist output. No settings, logs, developer tools or saved game paths.
foreach ($file in 'external.cmd','start.cmd','fps-unlock.ps1','FpsUnlock.Core.ps1','settings.example.json','THIRD_PARTY_LICENSE.txt') {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination $stage
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'QUICKSTART.txt') -Destination (Join-Path $stage 'README.txt')
Copy-Item -LiteralPath (Join-Path $dir 'work\external\ExternalDisplay.exe') -Destination (Join-Path $stage 'work\external')
Copy-Item -LiteralPath (Join-Path $dir 'external\fsr1\license.txt') -Destination (Join-Path $stage 'licenses\AMD-FSR1.txt')
$nv = Get-Content -LiteralPath (Join-Path $dir 'external\nvof\nvOpticalFlowCommon.h') -Raw -Encoding UTF8
if ($nv -notmatch '(?s)\A/\*.*?SPDX-License-Identifier: MIT.*?\*/') { throw 'NVIDIA notice missing' }
$Matches[0] | Set-Content -LiteralPath (Join-Path $stage 'licenses\NVIDIA-Optical-Flow.txt') -Encoding UTF8
$backend = Join-Path $stage "cache\$archiveName"
Copy-Item -LiteralPath $BackendArchive -Destination $backend
if ((Get-FileHash -LiteralPath $backend).Hash -ne $script:BackendRelease.sha256) { throw 'Archive changed' }

$image = [IO.File]::ReadAllBytes((Join-Path $stage 'work\external\ExternalDisplay.exe'))
foreach ($encoding in [Text.Encoding]::ASCII, [Text.Encoding]::Unicode) {
    $strings = $encoding.GetString($image)
    if ($strings -match '(?i)[a-z]:[\\/]Users[\\/]' -or $strings.Contains($dir)) {
        throw 'Release contains a private build path.'
    }
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $false)
$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $name" | Set-Content -LiteralPath "$zip.sha256" -Encoding Ascii
Write-Host "Package: $zip"
Write-Host "SHA256: $hash"
