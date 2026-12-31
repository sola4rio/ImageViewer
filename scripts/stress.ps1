# Large folders, huge images and low memory. Results go to docs/perf. Uses the release build.
# Test data is created once in testdata\stress (about 100,000 small files).
param([int[]]$Counts = @(500, 10000, 100000))
. (Join-Path $PSScriptRoot 'common.ps1')
$perf = Find-Binary 'tests\Release\perf.exe'
$work = Join-Path $Root 'testdata\stress'
Start-Report 'stress'
foreach ($count in $Counts) { Invoke-Step "folder with $count images" $perf @('large', $work, "$count") }
Invoke-Step 'mark and delete 10,000 images' $perf @('delete', '10000')
Invoke-Step 'clear the marks of 1000 folders' $perf @('clearmarks', '1000')
Invoke-Step 'select and remove 1000 folders soon after startup' $perf @('remove', (Join-Path $Root 'testdata\jpg'), '30', '1000')
Invoke-Step 'cleanup of 50,000 copies' $perf @('cleanup', '50000')
Invoke-Step 'clearing 50,000 copies' $perf @('clearcopies', '50000', (Join-Path $Root 'testdata\jpg\folder1'))
Invoke-Step 'moving 50,000 copies' $perf @('movecopies', '50000')
Invoke-Step '1000 folders' $perf @('manyfolders', $work, '1000')
Invoke-Step '1000 folders, 10,000 records: sort, rate, filter' $perf @('sort', (Join-Path $work 'folders1000'), '1000')
Invoke-Step '1000 folders: reload, unresponsive location' $perf @('reload', (Join-Path $work 'folders1000'), '1000')
$images = Join-Path $Root 'testdata\jpg\folder1'
foreach ($mb in 300, 450, 600) { Invoke-Step "process limited to $mb MB" $perf @('memory', $images, "$mb") }
Invoke-Step 'PDF of 1000 pages and 500 MB' $perf @('largepdf', '1000')
Invoke-Step 'PDF of 1000 pages and 500 MB, copied locally' $perf @('largepdf', '1000', 'copies')
Invoke-Step 'huge images' $perf @('huge', $work)
Complete-Report
