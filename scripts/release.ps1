# Checks a release tag and creates the files to distribute. Used by .github/workflows/release.yml.
# ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
#   -Tag        vX.Y.Z. Must match project(VERSION), and CHANGELOG.md must describe that version. Without it, only a trial.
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

$project = [regex]::Match([IO.File]::ReadAllText((Join-Path $SourceFolder 'CMakeLists.txt')), 'project\(ImageViewer VERSION (\d+\.\d+\.\d+)[\s)]')
if (-not $project.Success) { throw 'No version in CMakeLists.txt' }
$version = $project.Groups[1].Value

$notes = 'Trial without a tag.'
if ($Tag) {
    if ($Tag -cne "v$version") { throw "The tag is $Tag, but the version in CMakeLists.txt is $version" }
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
$OutputFolder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFolder)
if (Test-Path -LiteralPath $OutputFolder) { throw "Already exists: $OutputFolder" }

# .NET instead of Compress-Archive and Get-FileHash, which are not found when PowerShell 7 started Windows PowerShell.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
function New-Zip([string]$Path, [string[]]$Files) {
    $zip = [IO.Compression.ZipFile]::Open($Path, 'Create')
    try {
        foreach ($file in $Files) { [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, (Get-Item -LiteralPath $file).FullName, (Split-Path $file -Leaf)) }
    } finally { $zip.Dispose() }
}

# dist is distributed. The symbols are kept apart from it, to investigate crashes.
$dist = Join-Path $OutputFolder 'dist'
$kept = Join-Path $OutputFolder 'symbols'
New-Item -ItemType Directory -Force $dist, $kept | Out-Null
$name = "ImageViewer-$version-win-x64.zip"
New-Zip (Join-Path $dist $name) @($Binary)
New-Zip (Join-Path $kept "ImageViewer-$version-symbols.zip") @($Binary, $Symbols)
$sha = [Security.Cryptography.SHA256]::Create()
try { $hash = [BitConverter]::ToString($sha.ComputeHash([IO.File]::ReadAllBytes((Join-Path $dist $name)))).Replace('-', '').ToLowerInvariant() } finally { $sha.Dispose() }
$utf8 = New-Object Text.UTF8Encoding $false
[IO.File]::WriteAllText((Join-Path $dist "$name.sha256"), "$hash  $name`n", $utf8)
[IO.File]::WriteAllText((Join-Path $OutputFolder 'notes.md'), "$notes`n`nSHA-256: ``$hash```n", $utf8)
"${name}: $hash"
