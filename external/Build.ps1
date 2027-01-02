#requires -Version 5.1
[CmdletBinding()]
param([string]$VsRoot = '', [switch]$TestLayer, [switch]$Hook, [switch]$TestHook, [switch]$RuntimeTest, [switch]$TestNative, [string]$ReShadeSdk = '', [switch]$Native,
      [switch]$LabHost, [switch]$LiveNative, [switch]$TestLiveNative, [string]$QuickRoot = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$extra = @()
if ($TestLiveNative) { $LiveNative = $true }
if (($LiveNative -or $LabHost) -and ($Native -or $TestNative -or $Hook -or $TestHook -or $TestLayer -or $RuntimeTest -or ($LiveNative -and $LabHost))) {
    throw '请分别构建独立宿主和运行时采集层。'
}
if ($TestNative) { $Native = $true }
if ($Native -and ($Hook -or $TestHook -or $TestLayer -or $RuntimeTest)) { throw '原生采集层需要单独构建。' }
if ($RuntimeTest -and ($Hook -or $TestHook -or $TestLayer)) { throw '请单独使用 -RuntimeTest。' }
if (($Hook -or $TestHook) -and $TestLayer) { throw '请分别使用 -Hook 和 -TestLayer。' }
if ($TestHook) {
    & $PSCommandPath -VsRoot $VsRoot -Hook -ReShadeSdk $ReShadeSdk
    $Hook = $false
}
if ($LabHost -or $LiveNative) {
    $out = Join-Path $root 'work\live'
    $lab = Join-Path $out 'Dx11Lab.exe'
    $stamp = Join-Path $out 'Dx11Lab.sha256'
    if ($LabHost) {
        if (Test-Path -LiteralPath $lab) { throw '独立宿主已存在。运行时测试只需 -TestLiveNative。' }
        $source = 'dx11\native\lab\Dx11Lab.cpp'
        $program = 'Dx11Lab.exe'
        $shaders = 'Triangle','CameraPS','CameraCS','CameraDepthPS','NativeScene'
    } else {
        if ($TestLiveNative -and (!(Test-Path -LiteralPath $lab) -or !(Test-Path -LiteralPath $stamp) -or
            (Get-FileHash -LiteralPath $lab).Hash -ne (Get-Content -LiteralPath $stamp -Raw).Trim())) {
            throw '找不到已冻结的 Dx11Lab.exe 或校验失败。首次创建实验宿主请单独运行 -LabHost。'
        }
        $source = 'dx11\native\lab\LabObserver.cpp'
        $program = 'Dx11LabObserver.dll'
        $extra = @('/LD',(Join-Path $PSScriptRoot 'dx11\native\lab\LabDispatch.cpp'),(Join-Path $PSScriptRoot 'dx11\native\NativeHooks.cpp'))
        $shaders = 'PackVS','PackFrame','ReprojectVS','ReprojectPS'
    }
} elseif ($Hook -or $TestHook -or $RuntimeTest) {
    if (!$ReShadeSdk) { $ReShadeSdk = Join-Path $root 'work\reshade-sdk' }
    $ReShadeSdk = (Resolve-Path -LiteralPath $ReShadeSdk).Path
    if (!(Test-Path -LiteralPath (Join-Path $ReShadeSdk 'reshade.hpp'))) {
        throw '需要 ReShade 6.9.1 SDK，请使用 -ReShadeSdk 指定 include 目录。'
    }
    $out = Join-Path $root 'work\hook'
    $extra = @("/external:I$ReShadeSdk", '/external:W0', "/I$PSScriptRoot")
    if ($RuntimeTest) {
        $source = 'dx11\hook\RuntimeTest.cpp'
        $out = Join-Path $root 'work\reshade-test'
        $program = 'RuntimeTest.exe'
        $shaders = 'Triangle','NativeScene'
    } elseif ($TestHook) {
        $source = 'dx11\hook\HookTest.cpp'
        $program = 'FrameBridgeTest.exe'
        & (Join-Path $PSScriptRoot 'dx11\hook\TestStubs.ps1') -Sdk $ReShadeSdk -OutFile (Join-Path $out 'HookStubs.h')
    } else {
        $source = 'dx11\hook\FrameBridge.cpp'
        $program = 'FrameBridge.addon64'
        $shaders = 'PackVS', 'PackFrame'
        $extra += '/LD'
    }
} elseif ($Native) {
    $out = Join-Path $root 'work\native'
    $source = 'dx11\native\NativeTest.cpp'
    $program = 'NativeLayerTest.exe'
    $extra = @("/I$PSScriptRoot",(Join-Path $PSScriptRoot 'dx11\native\NativeSdkTest.cpp'),'NativeHooks.lib')
} elseif ($TestLayer) {
    $out = Join-Path $root 'work\dx11'
    $source = 'dx11\LayerTest.cpp'
    $program = 'DepthMotionTest.exe'
    $shaders = 'Triangle', 'ScenePS', 'InspectPS'
} else {
    $out = Join-Path $root 'work\external'
    $source = 'External.cpp'
    $program = 'ExternalDisplay.exe'
}
if (!$Hook -and !$TestLayer -and !$RuntimeTest -and !$LabHost -and !$LiveNative) {
    $shaders = 'Triangle', 'Copy', 'FindMotion', 'Midpoint', 'CheckFrame', 'HudCopy', 'FlowLuma', 'DecodeFlow', 'OpticalMidpoint', 'SharedColor', 'GeometryMidpoint', 'PackVS', 'PackFrame', 'Upscale', 'ResolveArea', 'Sharpen'
}
if ($program -eq 'ExternalDisplay.exe') {
    if (!$QuickRoot -and (Test-Path "$root\work\quick\enabled")) { $QuickRoot = "$root\work\quick" }
    if ($QuickRoot) {
        $cuda = "$QuickRoot\sdk\nvidia"
        $extra += @('/DWITH_QUICKSR',"/external:I$QuickRoot\include","/external:I$cuda\cuda_runtime\include",
                    "/external:I$cuda\cuda_nvcc\include",'/external:W0',"$cuda\cuda_runtime\lib\x64\cudart_static.lib")
        $shaders += 'PackRgb','UnpackRgb','PackPair','RifeMidpoint','ReduceCenter'
    }
}
$kits = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
$sdk = Get-ChildItem -LiteralPath (Join-Path $kits 'Include') -Directory |
    Where-Object {
        (Test-Path -LiteralPath (Join-Path $_.FullName 'cppwinrt\winrt\Windows.Graphics.Capture.h')) -and
        (Test-Path -LiteralPath (Join-Path $kits "bin\$($_.Name)\x64\fxc.exe"))
    } | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (!$sdk) { throw '需要 Windows 10/11 SDK（含 x64 FXC 和 C++/WinRT）。' }
if (!$VsRoot) {
    $locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $locator) {
        $VsRoot = & $locator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
}
if (!$VsRoot) { throw '需要 Visual Studio C++ x64 编译工具，可通过 external\Build.ps1 -VsRoot 指定安装目录。' }
$msvc = Get-ChildItem -LiteralPath (Join-Path $VsRoot 'VC\Tools\MSVC') -Directory |
    Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'bin\Hostx64\x64\cl.exe') } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (!$msvc) { throw '找不到 x64 cl.exe。' }
$fxc = Join-Path $kits "bin\$($sdk.Name)\x64\fxc.exe"
$compiler = Join-Path $msvc.FullName 'bin\Hostx64\x64\cl.exe'
New-Item -ItemType Directory -Path $out -Force | Out-Null
if ($Native -or $LiveNative) {
    & (Join-Path $PSScriptRoot 'dx11\native\GenerateForwarders.ps1') -IncludeRoot $sdk.FullName -Output (Join-Path $out 'NativeForwarders.h')
}
if ($Native) {
    if ($TestNative) { $shaders += 'NativeScene','CameraDepthPS' }
    else { $shaders = 'PackVS','PackFrame' }
    $shaders += 'ReprojectVS','ReprojectPS'
}
if ($TestNative -or $TestHook -or $RuntimeTest) { $shaders += 'CameraPS','CameraCS' }
Push-Location -LiteralPath $out
try {
    foreach ($shader in $shaders) {
        $profile = if ($shader -in 'Triangle', 'PackVS', 'ReprojectVS') { 'vs_5_0' }
            elseif ($shader -in 'CameraCS', 'CheckFrame','PackRgb','PackPair') { 'cs_5_0' } else { 'ps_5_0' }
        $file = if ($TestLayer) { 'dx11\LayerTest.hlsl' }
            elseif ($shader -in 'CameraPS', 'CameraCS') { 'dx11\CameraTest.hlsl' }
            elseif ($shader -in 'PackVS', 'PackFrame') { 'dx11\PackFrame.hlsl' }
            elseif ($shader -in 'NativeScene','CameraDepthPS') { 'dx11\native\NativeTest.hlsl' }
            elseif ($shader -in 'ReprojectVS','ReprojectPS') { 'dx11\native\Reproject.hlsl' }
            elseif ($shader -in 'PackRgb','UnpackRgb') { 'quick\Convert.hlsl' }
            elseif ($shader -in 'PackPair','RifeMidpoint','ReduceCenter') { 'quick\Rife.hlsl' }
            elseif ($shader -eq 'CheckFrame') { 'CheckFrame.hlsl' }
            elseif ($shader -eq 'DecodeFlow') { 'DecodeFlow.hlsl' }
            else { 'Screen.hlsl' }
        # The mock SDK test supplies an exact profile for a stripped CS.
        $flags = @()
        if ($TestHook -and $shader -eq 'CameraCS') { $flags += '/Qstrip_reflect' }
        & $fxc /nologo /O3 @flags /T $profile /E $shader /Vn "g_$shader" /Fh "$shader.h" (Join-Path $PSScriptRoot $file) | Out-Host
        if ($LASTEXITCODE) { throw "FXC 编译 $shader 失败。" }
    }
    $includes = @("/I$($msvc.FullName)\include", '/I.')
    foreach ($name in 'ucrt', 'shared', 'um', 'winrt', 'cppwinrt') { $includes += "/I$($sdk.FullName)\$name" }
    $lib = Join-Path $kits "Lib\$($sdk.Name)"
    $cppFlags = @('/nologo','/std:c++20','/permissive-','/utf-8','/EHsc','/W4','/MT','/O2','/DUNICODE','/D_UNICODE','/DNOMINMAX')
    # Exclude local file paths from the portable executable's C++/WinRT diagnostics.
    if ($program -eq 'ExternalDisplay.exe') { $cppFlags += '/DWINRT_NO_SOURCE_LOCATION' }
    if ($Native) {
        & $compiler @cppFlags @includes /c (Join-Path $PSScriptRoot 'dx11\native\NativeHooks.cpp') | Out-Host
        if ($LASTEXITCODE) { throw 'NativeHooks.cpp 编译失败。' }
        $librarian = Join-Path $msvc.FullName 'bin\Hostx64\x64\lib.exe'
        & $librarian /nologo /OUT:NativeHooks.lib NativeHooks.obj | Out-Host
        if ($LASTEXITCODE) { throw '生成 NativeHooks.lib 失败。' }
        Write-Host "已构建 $out\NativeHooks.lib"
        if (!$TestNative) { return }
    }
    & $compiler @cppFlags @includes @extra `
        (Join-Path $PSScriptRoot $source) "/Fe:$program" /link /INCREMENTAL:NO `
        "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$lib\um\x64" "/LIBPATH:$lib\ucrt\x64" `
        ole32.lib user32.lib gdi32.lib d3d11.lib d3dcompiler.lib dxgi.lib dxguid.lib dcomp.lib dwmapi.lib windowsapp.lib winmm.lib | Out-Host
    if ($LASTEXITCODE) { throw "$program 编译失败。" }
    if ($Hook) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'dx11\hook\FrameBridge.fx') -Destination $out
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'dx11\hook\ReShade-LICENSE.md') -Destination $out
    }
    Write-Host "已构建 $out\$program"
    if ($LabHost) {
        (Get-FileHash -LiteralPath $lab).Hash | Set-Content -LiteralPath $stamp -Encoding Ascii
        Write-Host "宿主 SHA256 $((Get-FileHash -LiteralPath $lab).Hash)"
    }
    if ($TestLiveNative) {
        & $compiler @cppFlags @includes (Join-Path $PSScriptRoot 'dx11\native\lab\ReadLab.cpp') /Fe:ReadLab.exe /link /INCREMENTAL:NO `
            "/LIBPATH:$($msvc.FullName)\lib\x64" "/LIBPATH:$lib\um\x64" "/LIBPATH:$lib\ucrt\x64" `
            d3d11.lib dxgi.lib dxguid.lib ole32.lib windowsapp.lib | Out-Host
        if ($LASTEXITCODE) { throw 'ReadLab.exe 编译失败。' }
        & (Join-Path $PSScriptRoot 'dx11\native\lab\RunLab.ps1')
    }
    if ($TestLayer -or $TestHook -or $TestNative) {
        & (Join-Path $out $program) | Out-Host
        if ($LASTEXITCODE) { throw "$program 自检失败。" }
    }
} finally { Pop-Location }
