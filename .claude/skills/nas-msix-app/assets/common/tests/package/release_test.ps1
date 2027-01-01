# Checks scripts/release.ps1. ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
param([Parameter(Mandatory)][string]$Binary, [Parameter(Mandatory)][string]$Symbols, [Parameter(Mandatory)][string]$Version)
$ErrorActionPreference = 'Stop'
$name = '@@NAME@@'
$wholeFolder = @@WHOLE_FOLDER@@
$versionFile = '@@VERSION_FILE@@'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$script = Join-Path $root 'scripts\release.ps1'
$work = Join-Path ([IO.Path]::GetTempPath()) "$name-test-$([guid]::NewGuid().ToString('N'))"
$script:failed = 0
function Check([string]$What, [bool]$Ok) { if (-not $Ok) { "FAILED: $What"; $script:failed++ } }
function Fails([string]$Message, [scriptblock]$Action) { try { & $Action | Out-Null; $false } catch { "$_" -like "*$Message*" } }
function Write-Source([string]$Project, [string]$Log) {
    # The real file with another version
    $text = [IO.File]::ReadAllText((Join-Path $root $versionFile))
    $found = [regex]::Match($text, '@@VERSION_PATTERN@@').Groups[1]
    $copy = Join-Path $work $versionFile
    New-Item -ItemType Directory -Force (Split-Path $copy) | Out-Null
    [IO.File]::WriteAllText($copy, $text.Remove($found.Index, $found.Length).Insert($found.Index, $Project))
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
    $zipName = "$name-$Version-win-x64.zip"
    Check 'distributed files' (((Get-ChildItem "$out\dist").Name -join '|') -eq "$zipName|$zipName.sha256")
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    function Get-Entries([string]$Path) { $zip = [IO.Compression.ZipFile]::OpenRead($Path); try { ($zip.Entries.FullName | Sort-Object) -join '|' } finally { $zip.Dispose() } }
    $entries = (Get-Entries "$out\dist\$zipName") -split '\|'
    Check 'the program is distributed' ($entries -contains "$name.exe")
    Check 'symbols are not distributed' (-not ($entries -like '*.pdb'))
    if (-not $wholeFolder) { Check 'only the program is distributed' ($entries.Count -eq 1) }
    Check 'symbols are kept' ((Get-Entries "$out\symbols\$name-$Version-symbols.zip") -eq ((@((Split-Path $Binary -Leaf), (Split-Path $Symbols -Leaf)) | Sort-Object) -join '|'))
    [IO.Compression.ZipFile]::ExtractToDirectory("$out\dist\$zipName", "$work\files")
    function Get-Sha256([string]$Path) { [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes($Path))).Replace('-', '').ToLowerInvariant() }
    Check 'the same program' ((Get-Sha256 "$work\files\$name.exe") -eq (Get-Sha256 $Binary))
    $hash = Get-Sha256 "$out\dist\$zipName"
    Check 'SHA-256' ([IO.File]::ReadAllText("$out\dist\$zipName.sha256") -ceq "$hash  $zipName`n")
    Check 'notes' ([IO.File]::ReadAllText("$out\notes.md") -ceq "### $japanese`n- this`n`nSHA-256: ``$hash```n")
    Check 'an existing folder is not replaced' (Fails 'Already exists' { & $script -Tag "v$Version" -OutputFolder $out @files })

    & $script -OutputFolder "$work\trial" @files | Out-Null
    Check 'a trial without a tag' (Test-Path "$work\trial\dist\$zipName")
    Write-Source '9.9.9' "## 9.9.9`n- this`n"
    Check 'a program of another version' (Fails 'not 9.9.9' { & $script -Tag 'v9.9.9' -OutputFolder "$work\other" @files })
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
if ($failed) { exit 1 }
'release: ok'
