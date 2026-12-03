# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [ValidateRange(1, 64)][int]$Jobs = 8,
    [switch]$Test,
    [ValidateSet('Portable', 'Installer')][string]$Package
)
$ErrorActionPreference = 'Stop'
$taskRoot = [IO.Path]::GetFullPath($PSScriptRoot)
$taskBuildRoot = Join-Path $taskRoot 'build'
$taskLogs = Join-Path $taskBuildRoot 'logs'
$taskBuildLock = $null
$taskFailed = $false

function Invoke-BuildCommand {
    param([string]$Label, [string]$Program, [string[]]$Arguments)
    $taskLog = Join-Path $taskLogs ("{0}-{1}.log" -f $Configuration.ToLowerInvariant(), $Label)
    Write-Host "`n== $Label ==" -ForegroundColor Cyan
    $taskSavedPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue' # Native diagnostics on stderr are not a failure unless the exit code is nonzero.
    try {
        # PS 5 wraps native stderr in ErrorRecord. Log the original message,
        # without a misleading PowerShell exception header; retain the exit code.
        & $Program @Arguments 2>&1 | ForEach-Object { $_.ToString() } | Tee-Object -FilePath $taskLog
        $taskCode = $LASTEXITCODE
    } finally { $ErrorActionPreference = $taskSavedPreference }
    if ($taskCode -ne 0) { throw "$Label failed (exit $taskCode). Log: $taskLog" }
}

Push-Location -LiteralPath $taskRoot
try {
    New-Item -ItemType Directory -Path $taskLogs -Force | Out-Null
    try { $taskBuildLock = [IO.File]::Open((Join-Path $taskBuildRoot '.centweave-build.lock'), 'OpenOrCreate', 'ReadWrite', 'None') }
    catch { throw 'Another one-click build is running. Wait for it to finish.' }
    . (Join-Path $taskRoot 'tools\dev-shell.ps1')
    $taskTools = @('cmake.exe', 'ninja.exe', 'cl.exe')
    if ($Package) { $taskTools += 'cpack.exe' }
    foreach ($taskRequired in $taskTools) {
        if (!(Get-Command $taskRequired -ErrorAction SilentlyContinue)) { throw "Required build tool not found: $taskRequired" }
    }
    $taskPython = Get-Command python.exe -ErrorAction SilentlyContinue
    if (!$taskPython) {
        $taskPy = Get-Command py.exe -ErrorAction SilentlyContinue
        if ($taskPy) {
            $taskPythonPath = & $taskPy.Source -3 -c 'import sys; print(sys.executable)'
            if ($LASTEXITCODE -eq 0) { $taskPython = Get-Command $taskPythonPath -ErrorAction SilentlyContinue }
        }
    }
    if (!$taskPython) { throw 'Python 3.10+ is required. Install it and make python.exe or py.exe available.' }
    $taskPythonExe = $taskPython.Source
    Invoke-BuildCommand 'python' $taskPythonExe @('-c', 'import sys; assert sys.version_info >= (3,10), "Python 3.10+ is required"; print(sys.version)')
    $taskDependencies = Get-Content -LiteralPath (Join-Path $taskRoot 'dependencies.lock.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $taskMissing = @($taskDependencies.dependencies | Where-Object { !(Test-Path -LiteralPath (Join-Path $taskRoot "third_party\sources\$($_.name)")) })
    if ($taskMissing.Count) { Invoke-BuildCommand 'dependencies' $taskPythonExe @('tools/bootstrap.py') }
    $taskResources = Get-Content -LiteralPath (Join-Path $taskRoot 'resources\resource_manifest.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $taskMissingResources = @($taskResources.resources | Where-Object { !(Test-Path -LiteralPath (Join-Path $taskRoot "resources\$($_.file)")) })
    if ($taskMissingResources.Count) { Invoke-BuildCommand 'resources' $taskPythonExe @('tools/fetch_resources.py') }
    Invoke-BuildCommand 'licenses-resources' $taskPythonExe @('tools/verify_resources.py')

    $taskPreset = 'windows-' + $Configuration.ToLowerInvariant()
    Invoke-BuildCommand 'configure' 'cmake.exe' @('--preset', $taskPreset, "-DPython3_EXECUTABLE=$taskPythonExe")
    $taskBuildArguments = @('--build', '--preset', $taskPreset, '--parallel', "$Jobs")
    if (!$Test) { $taskBuildArguments += @('--target', 'Centweave') }
    Invoke-BuildCommand 'compile' 'cmake.exe' $taskBuildArguments
    if ($Test) { Invoke-BuildCommand 'tests' 'ctest.exe' @('--preset', $taskPreset, '--output-on-failure') }

    $taskBin = Join-Path $taskRoot 'bin'
    Invoke-BuildCommand 'publish' 'cmake.exe' @('--install', (Join-Path $taskBuildRoot 'windows-ninja'), '--config', $Configuration, '--prefix', $taskBin, '--component', 'CentweaveRuntime')
    foreach ($taskRuntimeFile in @('Centweave.exe', 'centweave_window_guard.dll', 'libfluidsynth-3.dll', 'sndfile.dll', 'LICENSE', 'THIRD_PARTY_NOTICES.md', 'LICENSES\manifest.json', 'resources\resource_manifest.json')) {
        if (!(Test-Path -LiteralPath (Join-Path $taskBin $taskRuntimeFile))) { throw "Published runtime file missing: $taskRuntimeFile" }
    }
    if ($Package) {
        $taskPackageGenerator = if ($Package -eq 'Installer') { 'NSIS' } else { 'ZIP' }
        $taskPackageConfig = Join-Path $taskBuildRoot 'windows-ninja\CPackConfig.cmake'
        Invoke-BuildCommand 'package' 'cpack.exe' @('--config', $taskPackageConfig, '-C', $Configuration, '-G', $taskPackageGenerator)
    }
    Write-Host "`nBuild succeeded. Run: $taskBin\Centweave.exe" -ForegroundColor Green
    Write-Host "Configuration: $Configuration | Logs: $taskLogs"
} catch {
    $taskFailed = $true
    Write-Host "`nBuild failed: $($_.Exception.Message)" -ForegroundColor Red
} finally {
    if ($taskBuildLock) { $taskBuildLock.Dispose() }
    Pop-Location
}
if ($taskFailed) { exit 1 }
exit 0
