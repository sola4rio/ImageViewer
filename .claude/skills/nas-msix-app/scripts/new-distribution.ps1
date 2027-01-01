# Writes the distribution files into an application's project. Nothing that exists is overwritten.
# ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
#   -Project      root of the project (the folder with .git)
#   -Name         name of the package, the program (<Name>.exe) and the certificate (CN=<Name>). It cannot change after the first release.
#   -Kind         cmake or dotnet: the defaults of the parameters below, and the language of the update code
#   -WholeFolder  distribute the whole folder of the program, not only the .exe
#   -UpdateCode   folder in the project for the code that looks for new versions. Without it, the code is not written.
param(
    [Parameter(Mandatory)][string]$Project,
    [Parameter(Mandatory)][string]$Name,
    [Parameter(Mandatory)][ValidateSet('cmake', 'dotnet')][string]$Kind,
    [string]$DisplayName = $Name,
    [string]$DataFolder = $Name,     # the application's folder in %LOCALAPPDATA%
    [string]$VersionFile,            # relative to the project
    [string]$VersionPattern,         # regular expression. Group 1 is X.Y.Z
    [string]$BuildCommand,           # builds the release and runs the tests
    [string]$Binary,                 # relative to the project, after the build command
    [string]$Symbols,
    [string]$Runner = 'windows-2025',
    [switch]$WholeFolder,
    [string]$UpdateCode
)
$ErrorActionPreference = 'Stop'
if ($Name -notmatch '^[A-Za-z][A-Za-z0-9]{2,49}$') { throw "-Name must be 3 to 50 ASCII letters and digits: $Name" }
if ($DataFolder -match '[<>:"|?*&'']' -or $DataFolder -match '^[\\/]|\.\.') { throw "-DataFolder must be a folder below LocalAppData: $DataFolder" }
$Project = (Get-Item -LiteralPath $Project).FullName

if ($Kind -eq 'cmake') {
    if (-not $VersionFile) { $VersionFile = 'CMakeLists.txt' }
    if (-not $VersionPattern) { $VersionPattern = 'project\(\s*[\w.-]+\s+VERSION\s+(\d+\.\d+\.\d+)[\s)]' }
    if (-not $BuildCommand) { $BuildCommand = 'cmake --workflow --preset release' }
    if (-not $Binary) { $Binary = "build/release/Release/$Name.exe" }
} else {
    if (-not $VersionFile) { $VersionFile = "$Name.csproj" }
    if (-not $VersionPattern) { $VersionPattern = '<Version>(\d+\.\d+\.\d+)</Version>' }
    if (-not $BuildCommand) { $BuildCommand = "dotnet publish $VersionFile -c Release -r win-x64 --self-contained -o build/publish" }
    if (-not $Binary) { $Binary = "build/publish/$Name.exe" }
}
if (-not $Symbols) { $Symbols = [IO.Path]::ChangeExtension($Binary, '.pdb') }
if ((Split-Path $Binary -Leaf) -ne "$Name.exe") { throw "The program must be $Name.exe: $Binary" }
$found = [regex]::Match([IO.File]::ReadAllText((Join-Path $Project $VersionFile)), $VersionPattern)
if (-not $found.Success) { throw "No version in $VersionFile. Give -VersionFile and -VersionPattern." }

$values = @{
    NAME = $Name; DATA_FOLDER = $DataFolder.Replace('/', '\')
    WHOLE_FOLDER = $(if ($WholeFolder) { '$true' } else { '$false' })
    VERSION_FILE = $VersionFile.Replace("'", "''"); VERSION_PATTERN = $VersionPattern.Replace("'", "''")
    BUILD_COMMAND = $BuildCommand; BINARY = $Binary.Replace("'", "''"); SYMBOLS = $Symbols.Replace("'", "''"); RUNNER = $Runner
}
$assets = Join-Path (Split-Path $PSScriptRoot -Parent) 'assets'
$common = Join-Path $assets 'common'
$plan = @(Get-ChildItem -LiteralPath $common -Recurse -File -Force | ForEach-Object { , @($_.FullName, (Join-Path $Project $_.FullName.Substring($common.Length + 1))) })
if ($UpdateCode) {
    $code = Join-Path $assets $(if ($Kind -eq 'cmake') { 'cpp' } else { 'csharp' })
    $plan += @(Get-ChildItem -LiteralPath $code -File | ForEach-Object { , @($_.FullName, (Join-Path (Join-Path $Project $UpdateCode) $_.Name)) })
}
$existing = @($plan | Where-Object { Test-Path -LiteralPath $_[1] } | ForEach-Object { $_[1] })
if ($existing) { throw "Already exists, nothing was written: $($existing -join ', ')" }

foreach ($item in $plan) {
    $text = [IO.File]::ReadAllText($item[0])
    $values.DISPLAY_NAME = if ($item[0] -like '*.xml') { [Security.SecurityElement]::Escape($DisplayName) } else { $DisplayName }
    foreach ($key in $values.Keys) { $text = $text.Replace("@@$key@@", $values[$key]) }
    if ($text -match '@@[A-Z_]+@@') { throw "Unknown placeholder $($matches[0]) in $($item[0])" }
    New-Item -ItemType Directory -Force (Split-Path $item[1]) | Out-Null
    [IO.File]::WriteAllText($item[1], $text, (New-Object Text.UTF8Encoding $false))
    $item[1].Substring($Project.Length + 1)
}
"version now: $($found.Groups[1].Value)"
'next: scripts\make-icons.ps1, then the two tests in tests\package'
