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
Invoke-Step 'flip' $perf @('flip', $Images)
Invoke-Step 'open, flip, close x100' $perf @('cycles', $Images)
Complete-Report
