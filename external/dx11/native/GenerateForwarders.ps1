# Generate plain COM forwarding methods from the local Windows SDK. The
# capture overrides and interface/lifetime policy live in NativeLayer.h.
param([Parameter(Mandatory)][string]$IncludeRoot, [Parameter(Mandatory)][string]$Output)
$ErrorActionPreference = 'Stop'

# Emit typed, source-level hooks for the SDK C calling convention. Only the
# declared entry points change. The host keeps its original COM objects.
$hooks = @{
    CreateVertexShader='createdVS'; CreatePixelShader='createdPS'; CreateComputeShader='createdCS'
    VSSetShader='vs'; PSSetShader='ps'; CSSetShader='cs'
    Draw='draw'; DrawIndexed='draw'; DrawInstanced='instances'; DrawIndexedInstanced='instances'
    Dispatch='dispatch'; ClearState='clear'; ExecuteCommandList='list'
    OMSetRenderTargets='finish'; OMSetRenderTargetsAndUnorderedAccessViews='finish'
    ClearDepthStencilView='depth'; ClearRenderTargetView='finish'; RSSetViewports='viewport'
    OMSetDepthStencilState='collect'; OMSetBlendState='collect'
    DrawAuto='opaque'; DrawIndexedInstancedIndirect='opaque'; DrawInstancedIndirect='opaque'
    Present='present'; ResizeBuffers='resize'
}
$declarations = [Collections.Generic.List[string]]::new()
$definitions = [Collections.Generic.List[string]]::new()

function Add-NativeCommand {
    param([string]$Interface,[string]$Method,[string]$ReturnType,[string]$Parameters,[string[]]$Arguments)
    $key = $hooks[$Method]
    if (!$key) { return }
    $symbol = "FrameBridge_$Method"
    $tail = if ($Arguments.Count) { ", $Parameters" } else { '' }
    $signature = "$ReturnType STDMETHODCALLTYPE $symbol($Interface* self$tail)"
    $declarations.Add("$signature;")
    $declarations.Add("#undef $($Interface)_$Method")
    $declarations.Add("#define $($Interface)_$Method $symbol")
    $definitions.Add("$signature {")
    $a,$b,$c = $Arguments
    $call = "self->$Method($($Arguments -join ', '));"
    if ($key -eq 'present' -or $key -eq 'resize') {
        $definitions.Add("    if (active) return active->$key(self, $($Arguments -join ', '));")
        $definitions.Add("    return $call")
    } elseif ($key.StartsWith('created')) {
        $out = $Arguments[-1]
        $vertex = if ($key -eq 'createdVS') { 'true' } else { 'false' }
        $definitions.Add("    HRESULT hr = $call")
        $definitions.Add("    if (active && hr==S_OK && $out) active->shaderCreated(*$out,$a,$b,$vertex);")
        $definitions.Add('    return hr;')
    } else {
        $definitions.Add('    auto* state = active ? active->events(self) : nullptr;')
        $before = switch ($key) {
            'finish'   { 'state->finishPass();' }
            'clear'    { 'state->finishPass();' }
            'viewport' { 'if (state->cameraPass) state->finishPass();' }
            'depth'    { "if ($b & D3D11_CLEAR_DEPTH) state->finishPass();" }
            'collect'  { 'state->collectWrites();' }
            'opaque'   { 'state->invalid=true;' }
            'list'     { 'state->invalid=true;' }
        }
        if ($before) { $definitions.Add("    if (state) { $before }") }
        $definitions.Add("    $call")
        $after = switch ($key) {
            'vs'        { "state->vsCamera=native_detail::cameraBinding($a);" }
            'ps'        { "state->psCamera=native_detail::cameraBinding($a); state->pixelSlots=inputs::lookup($a);" }
            'cs'        { "state->csCamera=native_detail::cameraBinding($a); state->computeSlots=inputs::lookup($a);" }
            'draw'      { "if ($a) state->onDraw();" }
            'instances' { "if ($a && $b) state->onDraw();" }
            'dispatch'  { "if ($a && $b && $c) state->consume(true);" }
            'clear'     { 'state->refreshShaders();' }
            'list'      { "if (!$b) state->refreshShaders();" }
        }
        if ($after) { $definitions.Add("    if (state) { $after }") }
    }
    $definitions.Add('}')
}

function New-Dx11Forwarder {
    param([string]$Class, [string]$Header, [string[]]$Interfaces)
    $sdk = Get-Content -LiteralPath (Join-Path $IncludeRoot $Header) -Raw
    $base = $Interfaces[-1]
    "struct $Class : $base {"
    "    Microsoft::WRL::ComPtr<$base> target;"
    "    explicit $Class($base* object) : target(object) {}"
    foreach ($iface in $Interfaces) {
        $match = [regex]::Match($sdk, "(?s)\b$iface\s*:\s*public\s+\w+\s*\{(.*?)\};")
        if (!$match.Success) { throw "SDK interface missing: $iface" }
        # CreateTexture* uses _In_reads_opt_(_Inexpressible_(...)).
        $body = $match.Groups[1].Value -replace '(?s)/\*.*?\*/','' -replace '\b_\w+_\s*(?:\((?:[^()]|\([^()]*\))*\))?','' -replace '\s+',' '
        $methods = [regex]::Matches($body, 'virtual (\w+) STDMETHODCALLTYPE (\w+)\s*\((.*?)\)\s*=\s*0;')
        if (!$methods.Count -or $methods.Count -ne [regex]::Matches($body, '\bvirtual\b').Count) {
            throw "Cannot read all SDK methods for $iface"
        }
        foreach ($method in $methods) {
            $ret = $method.Groups[1].Value
            $name = $method.Groups[2].Value
            $params = $method.Groups[3].Value.Trim()
            $names = if ($params -and $params -ne 'void') {
                foreach ($p in ($params -split ',')) {
                    if ($p -notmatch '(\w+)\s*(?:\[\s*\d+\s*\])?$') { throw "Unsupported SDK parameter: $p" }
                    $Matches[1]
                }
            }
            Add-NativeCommand $base $name $ret $params $names
            "    $ret STDMETHODCALLTYPE $name($params) override { return target->$name($($names -join ', ')); }"
        }
    }
    '};'
}

$lines = @(
    '#pragma once'
    'namespace dx11capture::native_detail {'
    New-Dx11Forwarder 'DeviceBase' 'um\d3d11.h' @('ID3D11Device')
    New-Dx11Forwarder 'ContextBase' 'um\d3d11.h' @('ID3D11DeviceChild', 'ID3D11DeviceContext')
    New-Dx11Forwarder 'SwapBase' 'shared\dxgi.h' @('IDXGIObject', 'IDXGIDeviceSubObject', 'IDXGISwapChain')
    '}'
)
$lines | Set-Content -LiteralPath $Output -Encoding Ascii
if ($definitions.Count -eq 0 -or $declarations.Count -ne 3*$hooks.Count) {
    throw 'Missing native D3D11 hooks in this SDK.'
}
$directory = Split-Path -Parent $Output
$declarations | Set-Content -LiteralPath (Join-Path $directory 'NativeCommands.h') -Encoding Ascii
$definitions | Set-Content -LiteralPath (Join-Path $directory 'NativeCommands.inl') -Encoding Ascii
