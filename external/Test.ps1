#requires -Version 5.1
[CmdletBinding()]
param([switch]$Window, [switch]$RequireNvofa, [switch]$SharedFrames)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'FpsUnlock.Core.ps1')
$testDir = Join-Path ([IO.Path]::GetTempPath()) ("fps-display-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDir | Out-Null
$settingsPath = Join-Path $testDir 'settings.json'
try {
    if ((Read-FpsSettings $testDir).externalDisplay -ne 'Off') { throw 'Expected opt-in default' }
    $legacy = [ordered]@{ schemaVersion = 1; fps = 240; gamePath = 'D:\游戏 目录\YuanShen.exe'; backgroundThrottle = $true }
    Write-FpsJson $settingsPath $legacy
    $settings = Read-FpsSettings $testDir
    if ($settings.externalDisplay -ne 'Off' -or $settings.fps -ne 240 -or !$settings.backgroundThrottle -or
        $settings.gamePath -ne $legacy.gamePath) { throw 'Legacy migration failed' }
    foreach ($mode in 'Scale', 'FrameGen', 'Both', 'Off') {
        $settings.externalDisplay = $mode
        Write-FpsJson $settingsPath $settings
        if ((Read-FpsSettings $testDir).externalDisplay -ne $mode) { throw "Lost mode $mode" }
    }
    $settings.externalDisplay = 'invalid'
    Write-FpsJson $settingsPath $settings
    $rejected = $false
    try { $null = Read-FpsSettings $testDir } catch { $rejected = $_.Exception.Message -like '*externalDisplay*' }
    if (!$rejected) { throw 'Invalid mode accepted' }
    Write-Host 'PASS: defaults, legacy settings, mode round-trip, invalid input.'
} finally {
    if (Test-Path -LiteralPath $settingsPath) { Remove-Item -LiteralPath $settingsPath }
    [IO.Directory]::Delete($testDir, $false)
}
$program = Get-FpsExternalProgram -Root $root
if ($RequireNvofa) { & $program --test-nvofa }
else { & $program --test }
if ($LASTEXITCODE) { throw 'GPU test failed' }
if ($SharedFrames) {
    & $program --test-ipc
    if ($LASTEXITCODE) { throw 'Shared frame test failed' }
}
if ($Window) {
    & $program --test-window
    if ($LASTEXITCODE) { throw 'Window capture test failed' }
}
