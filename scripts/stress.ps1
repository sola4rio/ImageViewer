# Large folders, huge images and low memory. Results go to docs/perf. Uses the release build.
# Test data is created once in testdata\stress (about 100,000 small files).
param([int[]]$Counts = @(500, 10000, 100000))
. (Join-Path $PSScriptRoot 'common.ps1')
$perf = Find-Binary 'tests\Release\perf.exe'
$work = Join-Path $Root 'testdata\stress'
Start-Report 'stress'
foreach ($count in $Counts) { Invoke-Step "folder with $count images" $perf @('large', $work, "$count") }
Invoke-Step 'huge images, low memory' $perf @('huge', $work)
Complete-Report
