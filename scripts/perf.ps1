# Response time and memory. Results go to docs/perf. Uses the release build.
#   -Images  folder with about 500 images (default: generated test data)
param([string]$Images)
. (Join-Path $PSScriptRoot 'common.ps1')
$perf = Find-Binary 'tests\Release\perf.exe'
$app = Find-Binary 'src\Release\ImageViewer.exe'
if (-not $Images) {
    $Images = Join-Path $Root 'testdata\jpg\folder1'
    if (-not (Test-Path -LiteralPath $Images)) {
        & (Find-Binary 'prototype\Release\proto_gen.exe') (Join-Path $Root 'testdata') 1 500
        if ($LASTEXITCODE -ne 0) { throw 'proto_gen failed' }
    }
}
Start-Report 'perf'
# One at a time: running them together would distort the results.
Invoke-Step 'startup' $perf @('startup', $app)
$parent = Join-Path $Root 'testdata\jpg'
if (-not (Test-Path -LiteralPath (Join-Path $parent 'folder30'))) {
    & (Find-Binary 'prototype\Release\proto_gen.exe') (Join-Path $Root 'testdata') 30 500
    if ($LASTEXITCODE -ne 0) { throw 'proto_gen failed' }
}
Invoke-Step 'startup with 30 folders' $perf @('startup', $app, $parent, '30')
Invoke-Step 'startup with 30 folders and 50,000 copies' $perf @('startup', $app, $parent, '30', 'copies')
Invoke-Step 'startup with 30 folders and 10,000 records' $perf @('startup', $app, $parent, '30', 'records')
Invoke-Step 'settings: open, apply' $perf @('settings', $app)
Invoke-Step 'settings with 50,000 copies: open, apply' $perf @('settings', $app, 'copies')
Invoke-Step 'copies: flip while copying, reopen' $perf @('copies', $Images)
Invoke-Step '30 folders: move, list, reorder' $perf @('folders', $parent, '30')
Invoke-Step '30 folders, 10,000 records: sort, rate, filter' $perf @('sort', $parent, '30')
Invoke-Step '30 folders: unregister from the screen edge' $perf @('edge', $parent, '30')
Invoke-Step 'history: 30 entries' $perf @('history', $parent, '30', '30')
Invoke-Step 'history: 10,000 entries' $perf @('history', $parent, '30', '10000')
Invoke-Step '30 folders: reload, unresponsive location' $perf @('reload', $parent, '30')
Invoke-Step 'flip' $perf @('flip', $Images)
foreach ($case in @(1920, 1080, 0), @(3840, 2160, 0), @(1920, 1080, 256), @(3840, 2160, 512), @(3840, 2160, 256)) {
    $name = if ($case[2]) { "$($case[2]) MB" } else { 'default limit' }
    Invoke-Step "hold $($case[0])x$($case[1]), $name" $perf @('hold', $Images, $case[0], $case[1], $case[2])
}
Invoke-Step 'jump, zoom, pan' $perf @('zoom', $Images)
$pdf = Join-Path $Root 'testdata\pdf'
Invoke-Step 'PDF, local, 1920x1080: open, turn, jump' $perf @('pdf', $pdf, 1920, 1080)
Invoke-Step 'PDF, local, 3840x2160: open, turn, jump' $perf @('pdf', $pdf, 3840, 2160)
Invoke-Step 'PDF, read into memory: open, turn, jump' $perf @('pdf', $pdf, 1920, 1080, 'external')
Invoke-Step 'PDF, copied locally: open, turn, jump' $perf @('pdf', $pdf, 1920, 1080, 'copies')
Invoke-Step 'PDF: jump, zoom, pan' $perf @('zoom', $pdf)
Invoke-Step 'PDF: open, flip, close x100' $perf @('cycles', $pdf)
Invoke-Step 'stretch small images' $perf @('stretch', 3840, 2160)
Invoke-Step 'mark and delete 500 images' $perf @('delete', '500')
Invoke-Step 'clear the marks of 30 folders' $perf @('clearmarks', '31')
Invoke-Step 'select and remove 300 folders soon after startup' $perf @('remove', $parent, '30', '300')
Invoke-Step 'open, flip, close x100' $perf @('cycles', $Images)
Complete-Report
