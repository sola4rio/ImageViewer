# Shared by perf.ps1 and stress.ps1. ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
$ErrorActionPreference = 'Stop'
$script:Root = Split-Path $PSScriptRoot -Parent
$script:Failed = 0

function Find-Binary([string]$Relative) {
    $path = Join-Path $Root "build\release\$Relative"
    if (-not (Test-Path -LiteralPath $path)) { throw "Not found: $path. Run: cmake --workflow --preset release" }
    $path
}

# Hardware only. No user name, computer name or image path is written.
function Start-Report([string]$Kind) {
    $git = (Get-Command git -ErrorAction Ignore).Source
    if (-not $git) {
        $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        $git = Join-Path (& $vswhere -latest -property installationPath) 'Common7\IDE\CommonExtensions\Microsoft\TeamFoundation\Team Explorer\Git\cmd\git.exe'
    }
    $commit = & $git -C $Root rev-parse --short HEAD
    $dirty = if (& $git -C $Root status --porcelain -- src tests CMakeLists.txt) { ' (with uncommitted changes)' } else { '' }
    $script:Log = Join-Path $Root "docs\perf\$(Get-Date -Format 'yyyy-MM-dd')-$commit-$Kind.txt"
    $os = Get-CimInstance Win32_OperatingSystem
    Set-Content -LiteralPath $Log -Encoding utf8 -Value $null
    Write-Report @(
        "date: $(Get-Date -Format 'yyyy-MM-dd HH:mm')"
        "commit: $commit$dirty"
        "os: $($os.Caption) $($os.Version)"
        "cpu: $((Get-CimInstance Win32_Processor | Select-Object -First 1).Name.Trim())"
        "ram: $([math]::Round($os.TotalVisibleMemorySize / 1MB, 1)) GB, free $([math]::Round($os.FreePhysicalMemory / 1MB, 1)) GB"
        Get-CimInstance Win32_VideoController | ForEach-Object { "gpu: $($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" }
    )
}

function Write-Report([string[]]$Lines) {
    $Lines
    Add-Content -LiteralPath $Log -Encoding utf8 -Value $Lines
}

function Invoke-Step([string]$Name, [string]$Exe, [string[]]$Arguments) {
    Write-Report "--- $Name"
    Write-Report @(& $Exe @Arguments)
    if ($LASTEXITCODE -ne 0) { $script:Failed++ }
}

function Complete-Report {
    Write-Report "steps with missed items: $Failed"
    if ($Failed) { exit 1 }
}
