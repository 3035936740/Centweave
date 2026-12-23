# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
param(
 [string]$Executable="$PSScriptRoot/../build/windows-ninja/bin/Release/Centweave-tail-controls.exe",
 [string]$ReportDirectory="$PSScriptRoot/../test-output/worker-state",
 [ValidateRange(0,127)][int]$NoteKey=69,
 [switch]$Exact,
 [string[]]$PluginPaths=@(
  $(if($env:CW_TEST_RASTERTONE_VST3){$env:CW_TEST_RASTERTONE_VST3}else{"$env:CommonProgramFiles/VST3/RasterTone.vst3"}),
  'C:/Program Files/Common Files/VST3/Magical8bitPlug2/Magical8bitPlug2.vst3',
  'C:/Program Files/Common Files/VST3/GB DrumBox/GB DrumBox.vst3',
  'C:/Program Files/Common Files/CLAP/MIDI Lens.clap',
  'C:/Program Files/Common Files/VST3/MIDI Lens.vst3'
 )
)
$ErrorActionPreference='Stop'
$Executable=(Resolve-Path -LiteralPath $Executable).Path
New-Item -ItemType Directory -Path $ReportDirectory -Force | Out-Null
$ReportDirectory=(Resolve-Path -LiteralPath $ReportDirectory).Path
$rows=[Collections.Generic.List[string]]::new()
$rows.Add("status`texitCode`tsha256`tnoteKey`texact`tplugin`tstdout`tstderr")
foreach($pluginPath in $PluginPaths){
 if(!(Test-Path -LiteralPath $pluginPath)){$rows.Add("missing`t`t`t$pluginPath`t`t");continue}
 if($pluginPath.Contains('"')){throw 'Invalid quote in plugin path'}
 $ordinal=$rows.Count-1
 $output=Join-Path $ReportDirectory "plugin-$ordinal.stdout.log"
 $errorLog=Join-Path $ReportDirectory "plugin-$ordinal.stderr.log"
 # The CLI owns bounded waits and terminates only its own worker on failure.
 $savedPreference=$ErrorActionPreference;$ErrorActionPreference='Continue'
 $probeMode=if($Exact){'--exact'}else{'--report'}
 & $Executable --plugin-worker-state-probe $pluginPath $probeMode $NoteKey 1> $output 2> $errorLog
 $probeExitCode=$LASTEXITCODE;$ErrorActionPreference=$savedPreference
 $status=if($probeExitCode -eq 0){'passed'}else{'failed'}
 $hash=''
 if(!(Get-Item -LiteralPath $pluginPath).PSIsContainer){$hash=(Get-FileHash -LiteralPath $pluginPath -Algorithm SHA256).Hash}
 $rows.Add("$status`t$probeExitCode`t$hash`t$NoteKey`t$Exact`t$pluginPath`t$output`t$errorLog")
 Write-Output "$status : $pluginPath"
}
[IO.File]::WriteAllLines((Join-Path $ReportDirectory 'summary.tsv'),$rows,[Text.UTF8Encoding]::new($false))
