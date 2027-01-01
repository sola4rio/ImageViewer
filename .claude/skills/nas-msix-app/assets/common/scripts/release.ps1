# Checks a release tag and creates the files to distribute. Used by .github/workflows/release.yml.
# ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
#   -Tag        vX.Y.Z. Must match the version in @@VERSION_FILE@@, and CHANGELOG.md must describe that version. Without it, only a trial.
#   -CheckOnly  checks the tag and creates nothing. Run it before the build.
param(
    [string]$Tag,
    [switch]$CheckOnly,
    [string]$Binary,
    [string]$Symbols,
    [string]$OutputFolder,
    [string]$SourceFolder = (Split-Path $PSScriptRoot -Parent)
)
$ErrorActionPreference = 'Stop'

$name = '@@NAME@@'
$wholeFolder = @@WHOLE_FOLDER@@ # the program needs the other files in its folder
$versionFile = '@@VERSION_FILE@@'
$project = [regex]::Match([IO.File]::ReadAllText((Join-Path $SourceFolder $versionFile)), '@@VERSION_PATTERN@@')
if (-not $project.Success) { throw "No version in $versionFile" }
$version = $project.Groups[1].Value

$notes = 'Trial without a tag.'
if ($Tag) {
    if ($Tag -cne "v$version") { throw "The tag is $Tag, but the version in $versionFile is $version" }
    $log = [IO.File]::ReadAllText((Join-Path $SourceFolder 'CHANGELOG.md')) -replace "`r`n", "`n"
    # From the heading of this version to the next one
    $section = [regex]::Match($log, "(?ms)^## \[?$([regex]::Escape($version))\]?(?![\d.])[^\n]*\n(.*?)(?=^## |\z)")
    $notes = $section.Groups[1].Value.Trim()
    if (-not $notes) { throw "CHANGELOG.md does not describe $version" }
}
if ($CheckOnly) { "ok: $version"; return }

$info = (Get-Item -LiteralPath $Binary).VersionInfo
$built = "$($info.FileMajorPart).$($info.FileMinorPart).$($info.FileBuildPart)"
if ($built -ne $version) { throw "The program is $built, not $version" }
if (-not (Test-Path -LiteralPath $Symbols -PathType Leaf)) { throw "Not found: $Symbols" }
if ((Split-Path (Get-Item -LiteralPath $Symbols).FullName) -ne (Split-Path (Get-Item -LiteralPath $Binary).FullName)) { throw 'The symbols must be in the folder of the program.' }
$OutputFolder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFolder)
if (Test-Path -LiteralPath $OutputFolder) { throw "Already exists: $OutputFolder" }

# .NET instead of Compress-Archive and Get-FileHash, which are not found when PowerShell 7 started Windows PowerShell.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
function New-Zip([string]$Path, [string]$Base, [string[]]$Files) {
    $zip = [IO.Compression.ZipFile]::Open($Path, 'Create')
    try {
        foreach ($file in $Files) { [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $file, $file.Substring($Base.Length + 1).Replace('\', '/')) }
    } finally { $zip.Dispose() }
}

# dist is distributed. The symbols are kept apart from it, to investigate crashes.
$dist = Join-Path $OutputFolder 'dist'
$kept = Join-Path $OutputFolder 'symbols'
New-Item -ItemType Directory -Force $dist, $kept | Out-Null
$Binary = (Get-Item -LiteralPath $Binary).FullName
$Symbols = (Get-Item -LiteralPath $Symbols).FullName
$folder = Split-Path $Binary
$files = if ($wholeFolder) { @(Get-ChildItem -LiteralPath $folder -Recurse -File | Where-Object Extension -ne '.pdb' | ForEach-Object FullName) } else { @($Binary) }
$zipName = "$name-$version-win-x64.zip"
New-Zip (Join-Path $dist $zipName) $folder $files
New-Zip (Join-Path $kept "$name-$version-symbols.zip") $folder @($Binary, $Symbols)
$sha = [Security.Cryptography.SHA256]::Create()
try { $hash = [BitConverter]::ToString($sha.ComputeHash([IO.File]::ReadAllBytes((Join-Path $dist $zipName)))).Replace('-', '').ToLowerInvariant() } finally { $sha.Dispose() }
$utf8 = New-Object Text.UTF8Encoding $false
[IO.File]::WriteAllText((Join-Path $dist "$zipName.sha256"), "$hash  $zipName`n", $utf8)
[IO.File]::WriteAllText((Join-Path $OutputFolder 'notes.md'), "$notes`n`nSHA-256: ``$hash```n", $utf8)
"${zipName}: $hash"
