# Runs the debug, release and asan workflows at the same time (separate output folders).
# ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
param([string[]]$Presets = @('debug', 'release', 'asan'))
$root = Split-Path $PSScriptRoot -Parent
$cmake = (Get-Command cmake -ErrorAction Ignore).Source
if (-not $cmake) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -property installationPath
    $cmake = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
}
$jobs = foreach ($p in $Presets) {
    Start-Job -Name $p -ArgumentList $cmake, $p, $root -ScriptBlock {
        param($cmake, $p, $root)
        Set-Location $root
        & $cmake --workflow --preset $p
        "EXIT $LASTEXITCODE"
    }
}
$jobs | Wait-Job -Timeout 540 | Out-Null
$ok = $true
foreach ($j in $jobs) {
    $out = @(Receive-Job $j)
    if ($j.State -ne 'Completed' -or $out[-1] -ne 'EXIT 0') { $ok = $false }
    "=== $($j.Name) ($($j.State))"
    $out | Where-Object { $_ -match 'warning|error|tests passed|tests failed|EXIT' } | Select-Object -Last 25
}
$jobs | Remove-Job -Force
if (-not $ok) { exit 1 }
