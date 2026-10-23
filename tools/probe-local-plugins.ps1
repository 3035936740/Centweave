# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
param(
    [string]$Executable = "$PSScriptRoot/../build/windows-ninja/bin/Release/Centweave-recording.exe",
    [string]$ReportDirectory = "$PSScriptRoot/../test-output/real-plugins",
    [ValidateRange(0,127)][int]$NoteKey = 69,
    [switch]$SineInput,
    [Nullable[uint32]]$ParameterId,
    [ValidateRange(0.0,1.0)][double]$ParameterValue = 0.5,
    [string[]]$PluginPaths = @(
        'C:/Program Files/Common Files/VST3/GB DrumBox/GB DrumBox.vst3',
        'C:/Program Files/Common Files/VST3/FAMISYNTH-II/into VST3 folder/FAMISYNTH-II/FAMISYNTH-II.vst3',
        'C:/Program Files/Common Files/VST3/Magical8bitPlug2/Magical8bitPlug2.vst3',
        'C:/Program Files/Common Files/CLAP/MIDI Lens.clap',
        'C:/Program Files/Common Files/VST3/MIDI Lens.vst3'
    )
)
$ErrorActionPreference='Stop'
$Executable=(Resolve-Path -LiteralPath $Executable).Path
New-Item -ItemType Directory -Path $ReportDirectory -Force | Out-Null
$ReportDirectory=(Resolve-Path -LiteralPath $ReportDirectory).Path
$results=@()
foreach($pluginPath in $PluginPaths){
    if(!(Test-Path -LiteralPath $pluginPath)){$results+=@{path=$pluginPath;status='missing'};continue}
    if($pluginPath.Contains('"')){throw 'Invalid quote in plugin path'}
    $ordinal=$results.Count
    $report=Join-Path $ReportDirectory "plugin-$ordinal.json"
    if($report.Contains('"')){throw 'Invalid quote in report path'}
    if(Test-Path -LiteralPath $report){Remove-Item -LiteralPath $report}
    $arguments='--probe-plugin "'+$pluginPath+'" "'+$report+'" '+$NoteKey
    if($SineInput){$arguments+=' --sine-input'}
    if($null -ne $ParameterId){$arguments+=' --parameter '+$ParameterId+' '+$ParameterValue.ToString([Globalization.CultureInfo]::InvariantCulture)}
    $process=Start-Process -FilePath $Executable -ArgumentList $arguments -WindowStyle Hidden -PassThru
    $finished=$process.WaitForExit(15000)
    if(!$finished){$process.Kill();$process.WaitForExit();$status='timeout'}else{$status=if($process.ExitCode -eq 0){'passed'}else{'failed'}}
    $entry=@{path=$pluginPath;status=$status;exitCode=$process.ExitCode;sha256=(Get-FileHash -LiteralPath $pluginPath -Algorithm SHA256).Hash}
    if(Test-Path -LiteralPath $report){$entry.report=Get-Content -LiteralPath $report -Raw -Encoding UTF8 | ConvertFrom-Json}
    $process.Dispose();$results+=$entry
}
$results | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $ReportDirectory 'summary.json') -Encoding UTF8
$results | ForEach-Object {"$($_.status): $($_.path)"}
