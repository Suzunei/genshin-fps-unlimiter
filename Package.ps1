#requires -Version 5.1
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^v[0-9]+\.[0-9]+\.[0-9]+$')][string]$Version,
    [string]$VsRoot = '',
    [string]$BackendArchive = '',
    [switch]$AI,
    [string]$Python = 'python',
    [string]$PortablePlans = ''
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
$buildArgs = @{ VsRoot = $VsRoot }
if ($AI) {
    $quick = Join-Path $PSScriptRoot 'work\quick'
    $buildArgs.QuickRoot = $quick
    $runtime = Join-Path $quick 'deps\tensorrt_libs\nvinfer_10.dll'
    if ((Get-FileHash -LiteralPath $runtime).Hash -ne '38E057090157DB9F3C756EEDCDD0948CD24045A0280EE06ED4CFFD3B6615206C') {
        throw 'Expected Windows TensorRT runtime 10.13.3.9 for CUDA 12.'
    }
}
& (Join-Path $dir 'external\Build.ps1') @buildArgs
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
if ($AI) {
    $tools = Join-Path $dir 'external\quick'
    $target = Join-Path $stage 'work\external\quick'
    New-Item -ItemType Directory -Path $target -Force | Out-Null
    $sizes = '1366x768','1280x720','1600x900','1920x1080','1280x800','1440x900','2560x1440'
    if (!$PortablePlans) {
        $PortablePlans = Join-Path $dir 'portable'
        & $Python "$tools\build.py" --work $quick --portable --output $PortablePlans @sizes
        if ($LASTEXITCODE) { throw 'Portable QuickSR build failed' }
        & $Python "$tools\rife.py" --work (Join-Path $PSScriptRoot 'work') --portable --output $PortablePlans
        if ($LASTEXITCODE) { throw 'Portable RIFE build failed' }
    }
    $plans = @('rife422-lite-512x288.plan') + @($sizes | ForEach-Object { "small15-$_.plan" })
    foreach ($file in $plans) {
        Copy-Item -LiteralPath (Join-Path $PortablePlans $file) -Destination $target
    }
    # Deserialize only trusted local builds. Reject normal per-device plans.
    & $Python "$tools\verify_plans.py" $quick $target @plans
    if ($LASTEXITCODE) { throw 'Portable plan verification failed' }
    Copy-Item -LiteralPath $runtime -Destination $target
    Copy-Item -LiteralPath "$PSScriptRoot\ai.cmd" -Destination $stage
    foreach ($file in 'NOTICE.txt','QuickSRNet.txt','RIFE.txt') {
        Copy-Item -LiteralPath "$tools\licenses\$file" -Destination "$stage\licenses"
    }
    Copy-Item -LiteralPath "$quick\deps\tensorrt_cu12_libs-10.13.3.9.dist-info\LICENSE.txt" `
        -Destination "$stage\licenses\NVIDIA-TensorRT.txt"
    Copy-Item -LiteralPath "$quick\sdk\nvidia_cuda_runtime_cu12-12.9.79.dist-info\licenses\License.txt" `
        -Destination "$stage\licenses\NVIDIA-CUDA.txt"
    & "$stage\work\external\ExternalDisplay.exe" --test-hybrid
    if ($LASTEXITCODE) { throw 'Hybrid test failed inside package' }
}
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
