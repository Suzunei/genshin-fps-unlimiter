#requires -Version 5.1
[CmdletBinding()]
param([string]$Python = 'python', [string]$VsRoot = '',
      [string[]]$Sizes = @('1366x768','1280x720','1600x900','1920x1080'),
      [switch]$PlansOnly, [switch]$Hybrid, [string]$SevenZip = "$env:ProgramFiles\7-Zip\7z.exe")
$ErrorActionPreference = 'Stop'
$external = Split-Path -Parent $PSScriptRoot
$root = Split-Path -Parent $external
$work = Join-Path $root 'work\quick'
$dest = Join-Path $root 'work\external\quick'
$deps = Join-Path $work 'deps'
$sdk = Join-Path $work 'sdk'
$inc = Join-Path $work 'include'
New-Item -ItemType Directory -Force -Path $dest,$inc | Out-Null

function Get-QuickFile([string]$Url, [string]$File, [string]$Hash) {
    if (!(Test-Path -LiteralPath $File)) {
        $temp = "$File.part"
        & curl.exe -fsSL --retry 3 $Url -o $temp
        if ($LASTEXITCODE) { throw "Download failed for $Url" }
        if ((Get-FileHash -LiteralPath $temp).Hash -ne $Hash) { throw "SHA256 mismatch for $temp" }
        Move-Item -LiteralPath $temp -Destination $File
    } elseif ((Get-FileHash -LiteralPath $File).Hash -ne $Hash) {
        throw "SHA256 mismatch for $File"
    }
}
if (!$PlansOnly) {
    # Keep all Python packages, build artifacts and downloaded files under work/.
    if (!(Test-Path "$deps\tensorrt_libs\nvinfer_10.dll") -or !(Test-Path "$deps\tensorrt_bindings")) {
        & $Python -m pip install --target $deps --only-binary=:all: --no-cache-dir --timeout 90 `
            --extra-index-url https://pypi.nvidia.com tensorrt-cu12-libs==10.13.3.9 `
            tensorrt-cu12-bindings==10.13.3.9 nvidia-cuda-runtime-cu12==12.9.79 numpy==2.3.5
        if ($LASTEXITCODE) { throw 'Failed to install the TensorRT build dependencies' }
    }
    if (!(Test-Path "$sdk\nvidia\cuda_nvcc\include\crt\host_config.h")) {
        & $Python -m pip install --target $sdk --only-binary=:all: --timeout 90 `
            nvidia-cuda-runtime-cu12==12.9.79 nvidia-cuda-nvcc-cu12==12.9.86
        if ($LASTEXITCODE) { throw 'Failed to install CUDA headers' }
    }
    $headers = @{
        'NvInferImpl.h'          = '73CBF708A2F8A57967CB86E97FC38EED096DF11C47B6D76090CBD8FCC21993EA'
        'NvInferLegacyDims.h'    = '3E10FE5B85545F2E956E6935271BADF0B1C72553B698000A61D46D69C5D53030'
        'NvInferPluginBase.h'    = '774E457B2E80F27502EA1AED8132949F6E0788251B5374948E1BFDC9DE9FB0EE'
        'NvInferRuntime.h'       = 'C6EF78BBD8D12C8AFFA22961D136951E87E7B4C2A405FE44AEF40B35264E3686'
        'NvInferRuntimeBase.h'   = 'CF979038F28817EBEE3B2899322AADDA4566DAFCD8A060C18BF2BDFF511DFC8A'
        'NvInferRuntimeCommon.h' = '9461C9D07403C5DD1F8A6DEA17FA5C3FE5CEF7C4290C6768370A1D8139D4AC5D'
        'NvInferRuntimePlugin.h' = 'D337B34B7B7EFC1C65BA3405A6551389063669CB0C51704F91578B5F817999FC'
        'NvInferVersion.h'       = '1A79848E8AD9A56930F08A630C01FC7DC2E6A0FDDE6904DCEEB1B47825F9BCED'
    }
    foreach ($name in $headers.Keys) {
        Get-QuickFile "https://raw.githubusercontent.com/NVIDIA/TensorRT/release/10.13/include/$name" `
            "$inc\$name" $headers[$name]
    }
    Get-QuickFile 'https://github.com/quic/aimet-model-zoo/releases/download/phase_2_january_artifacts/quicksrnet_small_1.5x_checkpoint_float32.pth.tar' `
        "$work\model.pth.tar" 'D82F213361F4ADC4E85D47728F0A59A3BE3014F8013CC6219B0F20507B75487A'
}

& $Python (Join-Path $PSScriptRoot 'build.py') @Sizes
if ($LASTEXITCODE) { throw 'Failed to build QuickSR plans' }
if ($Hybrid) {
    $rife = Join-Path $root 'work\rife'
    New-Item -ItemType Directory -Force -Path $rife | Out-Null
    if (!(Test-Path -LiteralPath $SevenZip)) { throw 'Pass -SevenZip with the path to 7z.exe' }
    if (!(Test-Path "$rife\deps\onnx") -or !(Test-Path "$rife\deps\google\protobuf")) {
        & $Python -m pip install --target "$rife\deps" --only-binary=:all: --no-deps `
            onnx==1.18.0 protobuf==5.29.5
        if ($LASTEXITCODE) { throw 'ONNX dependencies unavailable' }
    }
    $archive = Join-Path $rife 'rife_v4.22_lite.7z'
    Get-QuickFile 'https://github.com/AmusementClub/vs-mlrt/releases/download/external-models/rife_v4.22_lite.7z' `
        $archive 'E7C3872FD217663911F0B89A5940BDC314F5A061FD5FA8639FD1674D31D2F1CF'
    & $SevenZip e -y "-o$rife" $archive 'rife_v2\rife_v4.22_lite.onnx'
    if ($LASTEXITCODE) { throw 'Could not extract RIFE v2' }
    & $Python (Join-Path $PSScriptRoot 'rife.py')
    if ($LASTEXITCODE) { throw 'Failed to build RIFE plan' }
}
if (!$PlansOnly) {
    Copy-Item -LiteralPath "$deps\tensorrt_libs\nvinfer_10.dll" -Destination $dest -Force
    & (Join-Path $external 'Build.ps1') -VsRoot $VsRoot -QuickRoot $work
    New-Item -Path "$work\enabled" -ItemType File -Force | Out-Null
    if ($Sizes -contains '1366x768') {
        & "$root\work\external\ExternalDisplay.exe" --test-quick
        if ($LASTEXITCODE) { throw 'QuickSR GPU test failed' }
        if ($Hybrid) {
            & "$root\work\external\ExternalDisplay.exe" --test-hybrid
            if ($LASTEXITCODE) { throw 'RIFE + NVOFA GPU test failed' }
        }
    }
}
