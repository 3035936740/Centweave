# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [ValidateRange(1,86400)]
    [int]$DurationSeconds = 1800,
    [switch]$CaptureSystemAudioTrace,
    [switch]$ObserveLoopbackPackets,
    [switch]$TraceCallbackWindows
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$release = Join-Path $root 'build/windows-ninja/bin/Release'
$published = Join-Path $root 'bin'
$runId = (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + "-$PID"
$folder = (New-Item -ItemType Directory -Path (Join-Path $root "build/qualification/pf03-$runId")).FullName

$vstRoot = Join-Path $env:CommonProgramFiles 'VST3'
$inputs = @(
    @{ Directory = $published; Name = 'Centweave.exe' },
    @{ Directory = $published; Name = 'centweave_window_guard.dll' },
    @{ Directory = $published; Name = 'libfluidsynth-3.dll' },
    @{ Directory = $published; Name = 'sndfile.dll' },
    @{ Directory = $release; Name = 'centweave_rt_probe.exe' },
    @{ Directory = $release; Name = 'CentweaveTestSynth.clap' },
    @{ Directory = $vstRoot; Name = 'RasterTone.vst3' },
    @{ Directory = (Join-Path $vstRoot 'Magical8bitPlug2'); Name = 'Magical8bitPlug2.vst3' },
    @{ Directory = (Join-Path $published 'resources/soundfonts'); Name = 'UprightPianoKW-small.sf2' }
)
$paths = @(foreach ($inputFile in $inputs) {
    $source = Join-Path $inputFile.Directory $inputFile.Name
    $target = Join-Path $folder $inputFile.Name
    Copy-Item -LiteralPath $source -Destination $target
    if ((Get-FileHash -LiteralPath $source).Hash -ne (Get-FileHash -LiteralPath $target).Hash) {
        throw "Copy hash mismatch for $source"
    }
    $target
})
$before = @(Get-FileHash -LiteralPath $paths)
ConvertTo-Json -InputObject $before | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $folder 'manifest.json')
$reportPath = Join-Path $folder 'report.json'
$probeExe = Join-Path $folder 'centweave_rt_probe.exe'
$probeArguments = @(
    '--scene', 'mixed-isolated', '--duration', $DurationSeconds, '--warmup', 5,
    '--worker', (Join-Path $folder 'Centweave.exe'),
    '--soundfont', (Join-Path $folder 'UprightPianoKW-small.sf2'),
    '--raster-vst3', (Join-Path $folder 'RasterTone.vst3'),
    '--magical-vst3', (Join-Path $folder 'Magical8bitPlug2.vst3'),
    '--report', $reportPath, '--trace-callback-overruns', '--observe-render-padding'
)
if ($ObserveLoopbackPackets) { $probeArguments += '--observe-loopback-packets' }
$captureWindows = $TraceCallbackWindows -or $CaptureSystemAudioTrace
if ($captureWindows) { $probeArguments += '--trace-callback-windows' }
Write-Host "Realtime qualification report: $reportPath"
# Keep a process handle open through the wait so the exit status remains readable.
$quotedArguments = @($probeArguments | ForEach-Object { '"' + $_ + '"' })
function Invoke-SystemAudioTrace {
    param([string]$Log, [string[]]$Arguments)
    $ErrorActionPreference = 'Continue'
    $PSNativeCommandUseErrorActionPreference = $false
    & wpr.exe @Arguments *> $Log
    return $LASTEXITCODE
}
$traceStarted = $false
$trace = $null
if ($CaptureSystemAudioTrace) {
    $traceName = "Centweave-PF03-$runId"
    $tracePath = Join-Path $folder 'system-audio.etl'
    $trace = [ordered]@{ instance = $traceName; path = $tracePath; startExitCode = $null; stopExitCode = $null }
    $trace.startExitCode = Invoke-SystemAudioTrace (Join-Path $folder 'wpr-start.log') @(
        '-start','Audio','-filemode','-recordtempto',$folder,'-instancename',$traceName
    )
    $traceStarted = $trace.startExitCode -eq 0
    if (!$traceStarted) {
        $trace | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $folder 'system-audio-trace.json')
        throw "WPR could not start the system audio trace. See $folder"
    }
}
try {
    $probeProcess = Start-Process -FilePath $probeExe -ArgumentList $quotedArguments -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput (Join-Path $folder 'run.log') -RedirectStandardError (Join-Path $folder 'run-error.log')
    try {
        $null = $probeProcess.Handle
        $probeProcess.WaitForExit()
        $probeExitCode = $probeProcess.ExitCode
    } finally {
        $probeProcess.Dispose()
    }
} finally {
    if ($traceStarted) {
        $trace.stopExitCode = Invoke-SystemAudioTrace (Join-Path $folder 'wpr-stop.log') @(
            '-stop',$tracePath,'Centweave PF-03 playback qualification','-instancename',$traceName
        )
        if ($trace.stopExitCode -ne 0) {
            $trace.cancelExitCode = Invoke-SystemAudioTrace (Join-Path $folder 'wpr-cancel.log') @(
                '-cancel','-instancename',$traceName
            )
        }
        $trace.traceAvailable = $trace.stopExitCode -eq 0 -and (Test-Path -LiteralPath $tracePath -PathType Leaf)
        $trace | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $folder 'system-audio-trace.json')
    }
}
$files = @(foreach ($item in $before) {
    $after = Get-FileHash -LiteralPath $item.Path -ErrorAction SilentlyContinue
    [pscustomobject]@{ path = $item.Path; before = $item.Hash; after = $after.Hash; match = $item.Hash -eq $after.Hash }
})
$allMatch = $files.match -notcontains $false
function Get-AudioTraceCorrelation($Report) {
    $clock = $Report.callbackTraceClock
    $anchor = $clock.anchor
    $thread = $Report.callbackOverrunTrace
    $windows = $Report.callbackWindows
    if ($captureWindows -and ($null -eq $windows -or
        $windows.recorded -le 0 -or $windows.omitted -ne 0 -or $windows.invalid -ne 0 -or
        $windows.path -ne ($reportPath + '.callback-windows.csv') -or
        !(Test-Path -LiteralPath $windows.path -PathType Leaf))) {
        throw 'Probe report has incomplete callback interval capture.'
    }
    if ($null -eq $anchor -or $anchor.qpcFrequencyHz -le 0 -or
        $null -eq $anchor.qpcBefore -or $null -eq $anchor.qpcAfter -or
        $anchor.qpcBefore -gt $anchor.qpcAfter -or $anchor.steadyNs -le 0 -or
        $clock.measurementStartSteadyNs -le 0 -or
        $clock.measurementEndSteadyNs -le $clock.measurementStartSteadyNs -or
        $clock.processId -le 0 -or $thread.lastAudioThreadId -le 0 -or
        [string]::IsNullOrWhiteSpace($Report.endpoint)) {
        throw 'Probe report has incomplete audio trace correlation data.'
    }

    # Avoid floating-point conversion of the absolute clock values.
    $frequency = [decimal]$anchor.qpcFrequencyHz
    $start = ([decimal]$clock.measurementStartSteadyNs - [decimal]$anchor.steadyNs) * $frequency / 1000000000
    $end = ([decimal]$clock.measurementEndSteadyNs - [decimal]$anchor.steadyNs) * $frequency / 1000000000
    $windowHash = if ($captureWindows) { (Get-FileHash -LiteralPath $windows.path).Hash }
    [pscustomobject]@{
        qpcFrequencyHz = $anchor.qpcFrequencyHz
        startQpcEarliest = [long]([math]::Floor([decimal]$anchor.qpcBefore + $start))
        startQpcLatest = [long]([math]::Ceiling([decimal]$anchor.qpcAfter + $start))
        endQpcEarliest = [long]([math]::Floor([decimal]$anchor.qpcBefore + $end))
        endQpcLatest = [long]([math]::Ceiling([decimal]$anchor.qpcAfter + $end))
        endpoint = $Report.endpoint
        device = $Report.device
        probeProcessId = $clock.processId
        lastAudioThreadId = $thread.lastAudioThreadId
        audioThreadChanges = $thread.audioThreadChanges
        callbackWindows = $windows
        callbackWindowSha256 = $windowHash
        childProcessIdsAtWarmup = @($Report.memory.afterWarmup.children | ForEach-Object { $_.pid })
    }
}
$report = $null
$reportError = $null
try {
    $report = Get-Content -Raw -Encoding UTF8 -LiteralPath $reportPath | ConvertFrom-Json
} catch {
    $reportError = $_.Exception.Message
}
$traceCorrelation = $null
$traceCorrelationError = $null
# Failed continuity gates still need clock and callback correlation.
if ($null -ne $report -and $null -ne $report.callbackTraceClock.measurementEndSteadyNs) {
    try { $traceCorrelation = Get-AudioTraceCorrelation $report }
    catch { $traceCorrelationError = $_.Exception.Message }
}
$expectedSources = @('UprightPianoKW-small.sf2','CentweaveTestSynth.clap','RasterTone.vst3','Magical8bitPlug2.vst3' |
    ForEach-Object { Join-Path $folder $_ })
$reportedSources = @($report.sources | ForEach-Object { $_.asset })
$sourcePathsMatch = $reportedSources.Count -eq $expectedSources.Count -and
    $report.workerExecutable -eq (Join-Path $folder 'Centweave.exe')
for ($i=0; $sourcePathsMatch -and $i -lt $expectedSources.Count; ++$i) {
    $sourcePathsMatch = $reportedSources[$i] -eq $expectedSources[$i]
}
$passed = $null -ne $probeExitCode -and $probeExitCode -eq 0 -and $allMatch -and $sourcePathsMatch -and
    $report.status -eq 'passed' -and $report.measuredSecondsAfterWarmup -ge $DurationSeconds -and
    (!$captureWindows -or $null -ne $traceCorrelation) -and
    (!$CaptureSystemAudioTrace -or $trace.traceAvailable)
$verification = [pscustomobject]@{
    exitCode = $probeExitCode; allMatch = $allMatch; files = $files; sourcePathsMatch = $sourcePathsMatch
    reportStatus = $report.status; reportError = $reportError; systemAudioTrace = $trace
    traceCorrelation = $traceCorrelation; traceCorrelationError = $traceCorrelationError
    requestedSeconds = $DurationSeconds; measuredSeconds = $report.measuredSecondsAfterWarmup
    passed = $passed
}
$verification | ConvertTo-Json -Depth 5 | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $folder 'final-file-verification.json')
if (!$passed) { throw "Realtime qualification failed. See $folder" }
Write-Host "Realtime qualification passed: $folder"
