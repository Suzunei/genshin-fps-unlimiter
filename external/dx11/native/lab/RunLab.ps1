#requires -Version 5.1
# Runs only the local, frozen sample. No input executable or process target.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$out = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..\..\..\work\live')).Path
$lab = Join-Path $out 'Dx11Lab.exe'
$expect = (Get-Content -LiteralPath (Join-Path $out 'Dx11Lab.sha256') -Raw).Trim()
if ((Get-FileHash -LiteralPath $lab).Hash -ne $expect) { throw 'Frozen lab EXE hash mismatch.' }
$originalTime = (Get-Item -LiteralPath $lab).LastWriteTimeUtc
Write-Output "Frozen lab SHA256 $expect"
& $lab
if ($LASTEXITCODE) { throw "Uninstrumented baseline failed with $LASTEXITCODE." }
$id = [guid]::NewGuid().ToString('N')
$log = Join-Path $out "$id.stdout"
$errLog = Join-Path $out "$id.stderr"
$reader = Join-Path $out 'ReadLab.exe'
try {
    $child = Start-Process -FilePath $lab -WorkingDirectory $out -ArgumentList '--observe' -PassThru -WindowStyle Hidden -RedirectStandardOutput $log -RedirectStandardError $errLog
    & $reader $child.Id
    $readStatus = $LASTEXITCODE
    if (!$child.WaitForExit(15000)) { throw 'Lab did not exit in 15 seconds.' }
    $child.WaitForExit()
    $lines = Get-Content -LiteralPath $log -Raw
    Write-Output $lines
    if ((Get-Item -LiteralPath $errLog).Length) { Get-Content -LiteralPath $errLog }
    if ($child.ExitCode -ne 0 -or $readStatus -ne 0) { throw "Lab exit $($child.ExitCode), reader exit $readStatus." }
    if ($lines -notmatch 'Host: (chain=[0-9A-Fa-f]+ device=[0-9A-Fa-f]+ context=[0-9A-Fa-f]+)') {
        throw 'Missing original COM identities.'
    }
    $identity = $Matches[1]
    if (!$lines.Contains("Present: $identity")) { throw 'Present returned different COM identities.' }
    if ($lines -notmatch 'presents=177 Present1=44 sampled=[1-9][0-9]* camera=[1-9][0-9]* color-only=[1-9][0-9]* errors=0\b') {
        throw 'Missing native events or capture failure.'
    }
    if (!$lines.Contains('original dispatch restored') -or !$lines.Contains('no ReShade.')) { throw 'Unload checks failed.' }
    if ((Get-FileHash -LiteralPath $lab).Hash -ne $expect -or (Get-Item -LiteralPath $lab).LastWriteTimeUtc -ne $originalTime) {
        throw 'Host EXE changed during verification.'
    }
    Write-Output 'PASS: same EXE and COM identities, live capture and complete unload.'
} finally {
    foreach ($file in $log,$errLog) {
        if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue }
    }
}
