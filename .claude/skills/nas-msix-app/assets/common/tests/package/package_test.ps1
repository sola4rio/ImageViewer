# Builds an unsigned package and checks what is inside. ASCII only: Windows PowerShell 5.1 reads files without a BOM as ANSI.
param([Parameter(Mandatory)][string]$Binary, [Parameter(Mandatory)][string]$Version)
$ErrorActionPreference = 'Stop'
$name = '@@NAME@@'
$wholeFolder = @@WHOLE_FOLDER@@
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$script = Join-Path $root 'scripts\package.ps1'
$work = Join-Path ([IO.Path]::GetTempPath()) "$name-test-$([guid]::NewGuid().ToString('N'))"
$out = Join-Path $work 'out'
$location = '\\server\share & more\My App'
$script:failed = 0
function Check([string]$What, [bool]$Ok) { if (-not $Ok) { "FAILED: $What"; $script:failed++ } }
# Get-FileHash is not found when PowerShell 7 started this process, as on GitHub Actions.
function Get-Sha256([string]$Path) { [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes($Path))) }
function Fails([scriptblock]$Action) { try { & $Action | Out-Null; $false } catch { $true } }
New-Item -ItemType Directory $work | Out-Null
try {
    & $script -Binary $Binary -Location $location -OutputFolder $out -Unsigned | Out-Null
    $four = "$Version.0"
    $msix = Join-Path $out "${name}_$four.msix"
    Check 'only the package and the App Installer file are created' ((((Get-ChildItem $out).Name | Sort-Object) -join '|') -eq ((@("$name.appinstaller", "${name}_$four.msix") | Sort-Object) -join '|'))

    [xml]$installer = Get-Content (Join-Path $out "$name.appinstaller") -Encoding utf8
    $main = $installer.AppInstaller.MainPackage
    Check 'installer location' ($installer.AppInstaller.Uri -eq "$location\$name.appinstaller")
    Check 'package location' ($main.Uri -eq "$location\${name}_$four.msix")
    Check 'installer versions' ($installer.AppInstaller.Version -eq $four -and $main.Version -eq $four)
    Check 'no automatic updates' ($null -eq $installer.AppInstaller.UpdateSettings)

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $files = Join-Path $work 'files'
    [IO.Compression.ZipFile]::ExtractToDirectory($msix, $files)
    [xml]$manifest = Get-Content (Join-Path $files 'AppxManifest.xml') -Encoding utf8
    $identity = $manifest.Package.Identity
    Check 'identity' ($identity.Name -eq $main.Name -and $identity.Publisher -eq $main.Publisher -and $identity.Publisher -eq "CN=$name")
    Check 'manifest version' ($identity.Version -eq $four)
    Check 'the same program' ((Get-Sha256 (Join-Path $files "$name.exe")) -eq (Get-Sha256 $Binary))
    $excluded = $manifest.Package.Properties.ChildNodes | Where-Object { $_.NamespaceURI -like '*/virtualization/*' }
    Check 'saved data stays in the usual folder' ($excluded.InnerText.Trim() -eq '$(KnownFolder:LocalAppData)\@@DATA_FOLDER@@')
    $names = Get-ChildItem $files -Recurse -File | ForEach-Object { $_.FullName.Substring($files.Length + 1) }
    $extra = if ($wholeFolder) { $names | Where-Object { $_ -like '*.pdb' } } else {
        $names | Where-Object { $_ -notmatch ('^(AppxManifest\.xml|AppxBlockMap\.xml|\[Content_Types\]\.xml|resources\.pri|update-source\.txt|' + [regex]::Escape($name) + '\.exe|Assets\\[\w.-]+\.png)$') }
    }
    Check "unexpected files: $extra" (-not $extra)
    Check 'where to look for new versions' ([IO.File]::ReadAllText((Join-Path $files 'update-source.txt')) -ceq "$location\$name.appinstaller")
    Check 'icons' (@($names | Where-Object { $_ -like 'Assets\*' }).Count -ge 10)

    Check 'an existing package is not replaced' (Fails { & $script -Binary $Binary -Location $location -OutputFolder $out -Unsigned })
    Check 'a relative location is refused' (Fails { & $script -Binary $Binary -Location 'share' -OutputFolder "$out-2" -Unsigned })
    Check 'signing is not skipped silently' (Fails { & $script -Binary $Binary -Location $location -OutputFolder "$out-3" })
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
if ($failed) { exit 1 }
'package: ok'
