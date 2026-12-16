# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
param([string]$Executable,[string]$Fixture,[string]$OutputDirectory,[string]$MpeFixture)
$ErrorActionPreference='Stop'
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$invalid=Join-Path $OutputDirectory 'invalid.clap'
[IO.File]::WriteAllText($invalid,'This is not a plugin binary.')
foreach($isolated in @($false,$true)){
    $reportDirectory=Join-Path $OutputDirectory "isolated-$isolated"
    & "$PSScriptRoot/../tools/probe-local-plugins.ps1" -Executable $Executable -PluginPaths @($Fixture,$invalid) -ReportDirectory $reportDirectory -Isolated:$isolated -ProjectStateRoundTrip
    $results=Get-Content -LiteralPath (Join-Path $reportDirectory 'summary.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    if($results.Count -ne 2){throw 'Missing probe results'}
    if($results[0].status -ne 'passed' -or $results[0].exitCode -ne 0 -or !$results[0].report.ok -or !$results[0].report.audible){throw 'Valid fixture must pass and produce audio'}
    if($results[1].status -ne 'failed' -or $results[1].exitCode -eq 0 -or $results[1].report.ok){throw 'Invalid plugin must fail with a nonzero exit code'}
    if($results[0].report.latencyIncludesBridge -ne $isolated){throw 'Incorrect hosting mode'}
    if(!$results[0].report.stateParametersMatch){throw 'Project parameter restoration failed'}
    if($results[0].report.inputBusCount -ne 1 -or $results[0].report.inputs.Count -ne 1 -or $results[0].report.restoredInputBusCount -ne 1){throw 'Input metadata missing from plugin report'}
    if($results[0].report.stateRestoreLifecycle -ne 'factory initial state before publication'){throw 'Project probe bypassed production factory restoration'}
    if($results[0].report.stateCapturePoint -ne 'before note and reference rendering'){throw 'State must be captured before the reference audio'}
    foreach($result in $results){
        if($null -eq $result.exitCode -or !(Test-Path -LiteralPath $result.stdout) -or !(Test-Path -LiteralPath $result.stderr)){throw 'Missing exit code or diagnostic logs'}
    }
}
# The bundled effect publishes latency at startup and has no note input.
# Rejecting a probe note must not discard its real audio in either host.
if($env:PROCESSOR_ARCHITECTURE -eq 'AMD64'){
    $effect=Join-Path $PSScriptRoot '../resources/preset-plugins/windows-x64/Oiko Wow.clap'
    foreach($isolated in @($false,$true)){
        $effectReport=Join-Path $OutputDirectory "effect-$isolated.json"
        $options=@('--sine-input','--project-state-roundtrip')
        if($isolated){$options+='--isolated'}
        & $Executable --probe-plugin $effect $effectReport @options | Out-Null
        if($LASTEXITCODE -ne 0){throw "CLAP effect probe failed (isolated=$isolated)"}
        $effectResult=Get-Content -LiteralPath $effectReport -Raw -Encoding UTF8 | ConvertFrom-Json
        if(!$effectResult.ok -or !$effectResult.audible -or $effectResult.noteAccepted -or $effectResult.restoredNoteAccepted -or
           !$effectResult.stateParametersMatch -or !$effectResult.stateAudioMatches){
            throw "Audio-only CLAP did not retain its input and state (isolated=$isolated)"
        }
    }
}
$defaultKeyReport=Join-Path $OutputDirectory 'default-key.json'
& $Executable --probe-plugin $Fixture $defaultKeyReport --isolated --project-state-roundtrip | Out-Null
if($LASTEXITCODE -ne 0){throw 'Flags without explicit note key must work'}
$defaultKey=Get-Content -LiteralPath $defaultKeyReport -Raw -Encoding UTF8 | ConvertFrom-Json
if(!$defaultKey.ok -or $defaultKey.noteKey -ne 69 -or !$defaultKey.latencyIncludesBridge){throw 'Invalid default-key isolated report'}
if($MpeFixture){
    $scan=Join-Path $OutputDirectory 'clap-note-ports.json'
    & $Executable --scan-plugin $MpeFixture $scan --clap-note-ports | Out-Null
    if($LASTEXITCODE -ne 0){throw 'Isolated CLAP note port scan failed'}
    $result=Get-Content -LiteralPath $scan -Raw -Encoding UTF8 | ConvertFrom-Json
    if(!$result.ok -or $null -eq $result.pitchSupport -or $null -eq $result.parameters){throw 'Legacy plugin scan fields missing'}
    $ports=$result.clapNotePorts
    if(!$ports.hasNotePorts -or $ports.descriptorId -ne 'org.centweave.test' -or $ports.descriptorVersion -ne '1' -or $ports.inputs.Count -ne 2){throw 'Missing CLAP descriptor or complete input list'}
    $unselected=$ports.inputs[0]
    if($unselected.index -ne 0 -or $unselected.id -ne 90 -or $unselected.name -ne 'MIDI 2 input' -or $unselected.supportedDialects -ne 8 -or $unselected.preferredDialect -ne 8){throw 'Scan lost an input the host cannot select'}
    $mpe=$ports.inputs[1]
    if($mpe.index -ne 1 -or $mpe.id -ne 91 -or $mpe.name -ne 'MIDI-MPE input' -or $mpe.supportedDialects -ne 4 -or $mpe.preferredDialect -ne 4){throw 'Scan lost the pure MIDI-MPE declaration'}
    $selected=$ports.selectedInput
    if($selected.index -ne 1 -or $selected.id -ne 91 -or $selected.dialect -ne 4){throw 'Scan did not identify the selected MIDI-MPE route'}
}
