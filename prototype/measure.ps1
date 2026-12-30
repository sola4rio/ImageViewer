# Measures prototypes B and C. Works in Windows PowerShell 5.1 and PowerShell 7.
# ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
#
#   -Images  folder whose subfolders contain images (local copy or NAS)
#   -Pdf     optional PDF file
#   -Soak    also run the 100-cycle memory test (about 10 minutes)
param(
    [Parameter(Mandatory)] [string]$Images,
    [string]$Pdf,
    [string]$Bin,
    [string]$Out,
    [string[]]$Sizes = @('1920x1080', '3840x2160'),
    [int]$BudgetMb = 0,
    [switch]$Soak
)
$ErrorActionPreference = 'Stop'
# $PSScriptRoot can be empty inside param() in Windows PowerShell 5.1.
if (-not $Bin) { $Bin = $PSScriptRoot }
if (-not $Out) { $Out = Join-Path $PSScriptRoot 'results' }
$viewer = Join-Path $Bin 'proto_viewer.exe'
$bench = Join-Path $Bin 'proto_bench.exe'
$Images = (Resolve-Path -LiteralPath $Images).ProviderPath
New-Item -ItemType Directory -Force $Out | Out-Null
$log = Join-Path $Out 'summary.txt'

# Hardware only. No user name, computer name or image path is written.
$os = Get-CimInstance Win32_OperatingSystem
@(
    "date: $(Get-Date -Format 'yyyy-MM-dd HH:mm')"
    "os: $($os.Caption) $($os.Version)"
    "cpu: $((Get-CimInstance Win32_Processor | Select-Object -First 1).Name)"
    "ram: $([math]::Round($os.TotalVisibleMemorySize / 1MB, 1)) GB, free $([math]::Round($os.FreePhysicalMemory / 1MB, 1)) GB"
    Get-CimInstance Win32_VideoController | ForEach-Object { "gpu: $($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" }
) | Tee-Object -FilePath $log

$failed = 0
function Invoke-Step([string]$name, [string]$exe, [string[]]$arguments) {
    "--- $name" | Tee-Object -FilePath $log -Append
    & $exe @arguments | Tee-Object -FilePath $log -Append
    if ($LASTEXITCODE -ne 0) {
        "FAILED with exit code $LASTEXITCODE" | Tee-Object -FilePath $log -Append
        $script:failed++
    }
}

# Timing steps run one at a time: running them together would distort the results.
$first = Get-ChildItem -LiteralPath $Images -Directory | Select-Object -First 1
$single = if ($first) { $first.FullName } else { $Images }
Invoke-Step 'read (B5)' $bench @('read', $single)
Invoke-Step 'decode (B2, B4)' $bench @('decode', $single)
if ($Pdf) { Invoke-Step 'pdf (B6)' $bench @('pdf', (Resolve-Path -LiteralPath $Pdf).ProviderPath) }
foreach ($size in $Sizes) {
    foreach ($test in 'flip', 'holdcold', 'folders') {
        $target = if ($test -eq 'folders') { $Images } else { $single }
        $csv = Join-Path $Out "$test-$size.csv"
        Invoke-Step "$test $size" $viewer @($target, '--test', $test, '--size', $size, '--budget-mb', "$BudgetMb", '--csv', $csv)
    }
}
if ($Soak) {
    Invoke-Step 'soak (C4)' $viewer @($Images, '--test', 'soak', '--cycles', '100', '--csv', (Join-Path $Out 'soak.csv'))
}
"finished, failed steps: $failed" | Tee-Object -FilePath $log -Append
if ($failed) { exit 1 }
