# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
param(
    [string]$Executable = "$PSScriptRoot/../bin/Centweave.exe",
    [string]$ReportDirectory = "$PSScriptRoot/../build/test-output/real-plugins",
    [switch]$Isolated,
    [switch]$ProjectStateRoundTrip,
    [ValidateRange(5,300)][int]$TimeoutSeconds=30,
    [ValidateRange(0,127)][int]$NoteKey = 69,
    [switch]$SineInput,
    [switch]$PitchChords,
    [ValidateSet('native','resample','time')][string]$HostPitch = 'native',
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
    if($Isolated){$arguments+=' --isolated'}
    if($ProjectStateRoundTrip){$arguments+=' --project-state-roundtrip'}
    if($SineInput){$arguments+=' --sine-input'}
    if($PitchChords){$arguments+=' --pitch-chords'}
    if($HostPitch -ne 'native'){$arguments+=' --host-pitch '+$HostPitch}
    if($null -ne $ParameterId){$arguments+=' --parameter '+$ParameterId+' '+$ParameterValue.ToString([Globalization.CultureInfo]::InvariantCulture)}
    $stdout=Join-Path $ReportDirectory "plugin-$ordinal.stdout.log"
    $stderr=Join-Path $ReportDirectory "plugin-$ordinal.stderr.log"
    # Own the process handle from Start through ExitCode. Start-Process -PassThru
    # can lose the exit code for short-lived processes in Windows PowerShell.
    $startInfo=New-Object System.Diagnostics.ProcessStartInfo
    $startInfo.FileName=$Executable
    $startInfo.Arguments=$arguments
    $startInfo.UseShellExecute=$false
    $startInfo.CreateNoWindow=$true
    $startInfo.RedirectStandardOutput=$true
    $startInfo.RedirectStandardError=$true
    $process=New-Object System.Diagnostics.Process
    $process.StartInfo=$startInfo
    if(!$process.Start()){throw 'Could not start plugin probe'}
    $stdoutRead=$process.StandardOutput.ReadToEndAsync()
    $stderrRead=$process.StandardError.ReadToEndAsync()
    $finished=$process.WaitForExit($TimeoutSeconds*1000)
    if(!$finished){$process.Kill();$process.WaitForExit();$status='timeout'}else{$status=if($process.ExitCode -eq 0){'passed'}else{'failed'}}
    [IO.File]::WriteAllText($stdout,$stdoutRead.GetAwaiter().GetResult())
    [IO.File]::WriteAllText($stderr,$stderrRead.GetAwaiter().GetResult())
    $hash=if(!(Get-Item -LiteralPath $pluginPath).PSIsContainer){(Get-FileHash -LiteralPath $pluginPath -Algorithm SHA256).Hash}else{''}
    $entry=@{path=$pluginPath;status=$status;exitCode=$process.ExitCode;sha256=$hash;isolated=[bool]$Isolated;projectStateRoundTrip=[bool]$ProjectStateRoundTrip;noteKey=$NoteKey;executableSha256=(Get-FileHash -LiteralPath $Executable -Algorithm SHA256).Hash;stdout=$stdout;stderr=$stderr}
    if(Test-Path -LiteralPath $report){$entry.report=Get-Content -LiteralPath $report -Raw -Encoding UTF8 | ConvertFrom-Json}
    $process.Dispose()
    if($PitchChords -and $entry.report.pitchProbe){
        # Status records execution only. A successful run may reveal a shared wheel.
        $entry.pitchResponse=$entry.report.pitchProbe.observedResponse
        $entry.heldResponse=$entry.report.pitchProbe.heldResponse
    }
    $results+=$entry
}
$results | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $ReportDirectory 'summary.json') -Encoding UTF8
$results | ForEach-Object {
    $response=if($_.pitchResponse){" [$($_.pitchResponse), held: $($_.heldResponse)]"}else{""}
    "$($_.status)$response - $($_.path)"
}
