# Creates the MSIX package and the App Installer file from the released program.
# ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
#   -Location    folder that the user's PC installs from, such as \\NAS\Apps\@@NAME@@. Nothing is written there.
#   -Thumbprint  certificate in Cert:\CurrentUser\My. Its subject must be CN=@@NAME@@.
param(
    [Parameter(Mandatory)][string]$Binary,
    [Parameter(Mandatory)][string]$Location,
    [Parameter(Mandatory)][string]$OutputFolder,
    [string]$Thumbprint,
    [switch]$Unsigned # for tests: Windows does not install it
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$name = '@@NAME@@'
$publisher = "CN=$name"
$wholeFolder = @@WHOLE_FOLDER@@ # the program needs the other files in its folder

if (-not $Unsigned -and -not $Thumbprint) { throw 'Give -Thumbprint of the signing certificate.' }
if ($Location -notmatch '^(\\\\[^\\]+\\[^\\]+|[A-Za-z]:\\)') { throw "Not a full path: $Location" }
$Location = $Location.TrimEnd('\')
if (-not $Unsigned) {
    $certificate = Get-Item -LiteralPath "Cert:\CurrentUser\My\$Thumbprint"
    if ($certificate.Subject -ne $publisher) { throw "The certificate is for $($certificate.Subject), not $publisher" }
    if ($certificate.NotAfter -lt (Get-Date)) { throw "The certificate expired on $($certificate.NotAfter)" }
}

$sdk = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\x64\makeappx.exe" |
    Sort-Object { [version]$_.Directory.Parent.Name } | Select-Object -Last 1 | ForEach-Object DirectoryName
if (-not $sdk) { throw 'The Windows SDK was not found.' }
function Invoke-Tool([string]$Name, [string[]]$Arguments) {
    $output = & (Join-Path $sdk $Name) @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Name failed ($LASTEXITCODE): $($output -join ' ')" }
}

$info = (Get-Item -LiteralPath $Binary).VersionInfo
$version = "$($info.FileMajorPart).$($info.FileMinorPart).$($info.FileBuildPart).0"
if ($version -eq '0.0.0.0') { throw "No version in $Binary" }
$package = "${name}_$version.msix"
$OutputFolder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFolder)
$target = Join-Path $OutputFolder $package
if (Test-Path -LiteralPath $target) { throw "Already exists: $target. A published package must not be replaced." }

$work = Join-Path ([IO.Path]::GetTempPath()) "$name-package-$([guid]::NewGuid().ToString('N'))"
$files = Join-Path $work 'files'
$utf8 = New-Object Text.UTF8Encoding $false
try {
    New-Item -ItemType Directory $files | Out-Null
    if ($wholeFolder) {
        Copy-Item -Path (Join-Path (Split-Path (Get-Item -LiteralPath $Binary).FullName) '*') $files -Recurse
        Get-ChildItem $files -Recurse -Filter *.pdb | Remove-Item
        if (-not (Test-Path -LiteralPath (Join-Path $files "$name.exe"))) { throw "No $name.exe in the folder of $Binary" }
    } else { Copy-Item -LiteralPath $Binary (Join-Path $files "$name.exe") }
    Copy-Item -LiteralPath (Join-Path $root 'packaging\Assets') $files -Recurse
    $manifest = [IO.File]::ReadAllText((Join-Path $root 'packaging\AppxManifest.xml'))
    $manifest = $manifest -replace '(?s)<!-- \{VERSION\}.*?-->\s*', ''
    [IO.File]::WriteAllText((Join-Path $files 'AppxManifest.xml'), $manifest.Replace('{VERSION}', $version), $utf8)

    # The index of the icon sizes. Without it Windows enlarges one size.
    Invoke-Tool 'makepri.exe' @('createconfig', '/cf', "$work\pri.xml", '/dq', 'ja-JP', '/o')
    [xml]$config = Get-Content "$work\pri.xml"
    $config.resources.SelectNodes('packaging') | ForEach-Object { [void]$config.resources.RemoveChild($_) } # keep every size in one file
    $config.Save("$work\pri.xml")
    Invoke-Tool 'makepri.exe' @('new', '/pr', $files, '/cf', "$work\pri.xml", '/of', "$files\resources.pri", '/o')
    # Where the installed application looks for new versions. Written after makepri, which would list it as a resource.
    [IO.File]::WriteAllText("$files\update-source.txt", "$Location\$name.appinstaller", $utf8)
    Invoke-Tool 'makeappx.exe' @('pack', '/d', $files, '/p', "$work\$package")
    if (-not $Unsigned) { Invoke-Tool 'signtool.exe' @('sign', '/fd', 'SHA256', '/sha1', $Thumbprint, '/s', 'My', "$work\$package") }

    $base = [Security.SecurityElement]::Escape($Location)
    # No UpdateSettings: the application announces new versions, and nothing is installed without the user's consent.
    [IO.File]::WriteAllText("$work\$name.appinstaller", (@(
        '<?xml version="1.0" encoding="utf-8"?>'
        "<AppInstaller xmlns=`"http://schemas.microsoft.com/appx/appinstaller/2021`" Version=`"$version`" Uri=`"$base\$name.appinstaller`">"
        "  <MainPackage Name=`"$name`" Publisher=`"$publisher`" Version=`"$version`" ProcessorArchitecture=`"x64`" Uri=`"$base\$package`"/>"
        '</AppInstaller>') -join "`n") + "`n", $utf8)

    New-Item -ItemType Directory -Force $OutputFolder | Out-Null
    Move-Item -LiteralPath "$work\$package" $target
    Move-Item -LiteralPath "$work\$name.appinstaller" (Join-Path $OutputFolder "$name.appinstaller") -Force
} finally {
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
Get-Item -LiteralPath $target, (Join-Path $OutputFolder "$name.appinstaller")
