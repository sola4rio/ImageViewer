# Checks scripts/release.ps1. ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
param([Parameter(Mandatory)][string]$Binary, [Parameter(Mandatory)][string]$Symbols, [Parameter(Mandatory)][string]$Version)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$script = Join-Path $root 'scripts\release.ps1'
$work = Join-Path ([IO.Path]::GetTempPath()) "iv-release-$([guid]::NewGuid().ToString('N'))"
$script:failed = 0
function Check([string]$What, [bool]$Ok) { if (-not $Ok) { "FAILED: $What"; $script:failed++ } }
function Fails([string]$Message, [scriptblock]$Action) { try { & $Action | Out-Null; $false } catch { "$_" -like "*$Message*" } }
function Write-Source([string]$Project, [string]$Log) {
    [IO.File]::WriteAllText("$work\CMakeLists.txt", "cmake_minimum_required(VERSION 3.28)`nproject(ImageViewer VERSION $Project LANGUAGES CXX)`n")
    [IO.File]::WriteAllText("$work\CHANGELOG.md", $Log)
}
function Test-Tag([string]$Tag) { & $script -Tag $Tag -CheckOnly -SourceFolder $work }
New-Item -ItemType Directory $work | Out-Null
try {
    $japanese = [string][char]0x8FFD + [char]0x52A0
    $log = "# Log`n`n## Unreleased`n`n- later`n`n## $Version - 2027-01-02`n`n### $japanese`n- this`n`n## 0.0.1`n`n- before`n"
    Write-Source $Version $log
    Check 'a matching tag' ((Test-Tag "v$Version") -eq "ok: $Version")
    foreach ($tag in 'v9.9.9', $Version, "V$Version", "v$Version.0", "v$Version-rc1") { Check "refused: $tag" (Fails 'but the version' { Test-Tag $tag }) }
    Write-Source $Version "## Unreleased`n`n- later`n"
    Check 'an undescribed version' (Fails 'does not describe' { Test-Tag "v$Version" })
    Write-Source $Version "## $Version`n`n## 0.0.1`n- before`n"
    Check 'an empty description' (Fails 'does not describe' { Test-Tag "v$Version" })
    Write-Source $Version "## ${Version}0`n- another version`n"
    Check 'a similar version' (Fails 'does not describe' { Test-Tag "v$Version" })

    Write-Source $Version $log.Replace("`n", "`r`n")
    $out = "$work\out"
    $files = @{ Binary = $Binary; Symbols = $Symbols; SourceFolder = $work }
    & $script -Tag "v$Version" -OutputFolder $out @files | Out-Null
    $name = "ImageViewer-$Version-win-x64.zip"
    Check 'distributed files' (((Get-ChildItem "$out\dist").Name -join '|') -eq "$name|$name.sha256")
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    function Get-Entries([string]$Path) { $zip = [IO.Compression.ZipFile]::OpenRead($Path); try { ($zip.Entries.FullName | Sort-Object) -join '|' } finally { $zip.Dispose() } }
    Check 'only the program is distributed' ((Get-Entries "$out\dist\$name") -eq 'ImageViewer.exe')
    Check 'symbols are kept' ((Get-Entries "$out\symbols\ImageViewer-$Version-symbols.zip") -eq 'ImageViewer.exe|ImageViewer.pdb')
    [IO.Compression.ZipFile]::ExtractToDirectory("$out\dist\$name", "$work\files")
    function Get-Sha256([string]$Path) { [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes($Path))).Replace('-', '').ToLowerInvariant() }
    Check 'the same program' ((Get-Sha256 "$work\files\ImageViewer.exe") -eq (Get-Sha256 $Binary))
    $hash = Get-Sha256 "$out\dist\$name"
    Check 'SHA-256' ([IO.File]::ReadAllText("$out\dist\$name.sha256") -ceq "$hash  $name`n")
    Check 'notes' ([IO.File]::ReadAllText("$out\notes.md") -ceq "### $japanese`n- this`n`nSHA-256: ``$hash```n")
    Check 'an existing folder is not replaced' (Fails 'Already exists' { & $script -Tag "v$Version" -OutputFolder $out @files })

    & $script -OutputFolder "$work\trial" @files | Out-Null
    Check 'a trial without a tag' (Test-Path "$work\trial\dist\$name")
    Write-Source '9.9.9' "## 9.9.9`n- this`n"
    Check 'a program of another version' (Fails 'not 9.9.9' { & $script -Tag 'v9.9.9' -OutputFolder "$work\other" @files })
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
if ($failed) { exit 1 }
'release: ok'
