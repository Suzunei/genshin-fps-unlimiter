#requires -Version 5.1
# This validates a local recording, not a live application.
[CmdletBinding()]
param()
$ErrorActionPreference='Stop'
$folder=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..\..\..\work\replay')).Path
$exe=Join-Path $folder 'NativeReplay.exe'
$trace=Join-Path $folder 'motion.trace'
if ((Get-FileHash -LiteralPath $trace -Algorithm SHA256).Hash -ne '7D20C1CE3C7DA69740C2D5F108E79293C4FFD2F5AD19D50E23BAB0AE63F7DACC') {
    throw 'Expected the original NVIDIA DX11 demo recording from this test.'
}
$session=New-Item -ItemType Directory -Path (Join-Path $folder ('verify-'+[guid]::NewGuid().ToString('N')))
$old=$env:NATIVE_REPLAY_SAMPLES
Push-Location $session.FullName
try {
    $env:NATIVE_REPLAY_SAMPLES='440,977'
    & $exe --headless --singlethread $trace > 'summary.log'
    if ($LASTEXITCODE) { throw "Replay failed with code $LASTEXITCODE." }
    $lines=Get-Content -LiteralPath 'summary.log'
    if ($lines -notcontains 'NATIVE_REPLAY first_present=11877 original_replay_device_context=1') {
        throw 'Replay Present did not discover the expected device and context.'
    }
    $lines | Where-Object {$_.StartsWith('NATIVE_CSV ')} | ForEach-Object {$_.Substring(11)} |
        Set-Content -LiteralPath frames.csv -Encoding Ascii
    $rows=Import-Csv -LiteralPath frames.csv
    if ($rows.Count -ne 1363) { throw "Expected 1363 pairs after initial Present. Saw $($rows.Count)." }
    $f=1
    foreach ($row in $rows) {
        ++$f
        if ([int]$row.frame -ne $f -or $row.width -ne '480' -or $row.height -ne '270' -or
            $row.slot -ne '3' -or $row.finite_mv -ne '129600' -or
            !([double]$row.depth_min -ge 0 -and [double]$row.depth_min -lt [double]$row.depth_max -and [double]$row.depth_max -le 1)) {
            throw "Unexpected result for frame $f."
        }
        $x=[double]$row.mean_x
        if ($f -ge 281 -and $f -le 599) { $valid=$x -lt -0.01 }
        elseif ($f -ge 807 -and $f -le 1147) { $valid=$x -gt 0.01 }
        else { $valid=[math]::Abs($x) -le 0.01 }
        if (!$valid) { throw "Unexpected camera motion at frame $f." }
    }
    foreach ($index in 440,977) {
        foreach ($suffix in 'depth.f32','mv.rg16f') {
            if ((Get-Item -LiteralPath "frame-$index.$suffix").Length -ne 518400) { throw 'Missing raw plane.' }
        }
    }
    Write-Output 'PASS: Present identity, 1363 depth/MV pairs, left / stationary / right, raw planes.'
    Write-Output "Results: $($session.FullName)"
} finally {
    Pop-Location
    $env:NATIVE_REPLAY_SAMPLES=$old
}
