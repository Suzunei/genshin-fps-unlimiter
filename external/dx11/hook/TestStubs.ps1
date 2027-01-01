# Generate fail-fast test doubles from the pinned SDK, preserving its actual
# C++ class layout. Only the methods explicitly implemented in HookTest.cpp
# may be called by the add-on under test.
param([string]$Sdk, [string]$OutFile)
$ErrorActionPreference = 'Stop'
$methods = @{}
foreach ($header in 'reshade_api_device.hpp', 'reshade_api.hpp') {
    $current = ''
    foreach ($line in Get-Content -LiteralPath (Join-Path $Sdk $header)) {
        if ($line -match '^\s*(api_object|device|device_object|command_list|command_queue|effect_runtime)( : public \w+)?\s*$') {
            $current = $Matches[1]
            $methods[$current] = @()
        } elseif ($line -match '^\s*};\s*$') {
            $current = ''
        } elseif ($current -and $line -match '^\s*virtual\s+(.+)\s*=\s*0;\s*$') {
            $methods[$current] += ($Matches[1].TrimEnd() + ' override { std::abort(); }')
        }
    }
}
$code = @('#pragma once', '#pragma warning(push)', '#pragma warning(disable:4100 4263 4264)', 'namespace reshade::api {')
foreach ($type in 'device', 'command_queue', 'command_list', 'effect_runtime') {
    $code += "struct Stub_$type : public $type {"
    $code += $methods['api_object']
    if ($type -ne 'device') { $code += $methods['device_object'] }
    $code += $methods[$type]
    $code += '};'
}
$code += @('}', '#pragma warning(pop)')
$code | Set-Content -LiteralPath $OutFile -Encoding Ascii
