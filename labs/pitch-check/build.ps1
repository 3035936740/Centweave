$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../../tools/dev-shell.ps1')
$build = Join-Path $PSScriptRoot 'build'
cmake -S $PSScriptRoot -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE) { throw 'Configure failed' }
cmake --build $build --parallel 4
if ($LASTEXITCODE) { throw 'Build failed' }
ctest --test-dir $build --output-on-failure
if ($LASTEXITCODE) { throw 'Tests failed' }
