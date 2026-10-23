# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Dot-source this file to import the installed x64 Visual Studio toolchain.
$ErrorActionPreference = 'Stop'
$OutputEncoding = New-Object System.Text.UTF8Encoding($false)
$taskCl = Get-Command cl.exe -ErrorAction SilentlyContinue
if ($taskCl -and $env:INCLUDE -and $env:LIB -and $env:VSCMD_ARG_TGT_ARCH -eq 'x64' -and (Get-Command rc.exe -ErrorAction SilentlyContinue) -and (Get-Command mt.exe -ErrorAction SilentlyContinue)) { return }

$taskVsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$taskVsInstall = $null
if (Test-Path -LiteralPath $taskVsWhere) {
    $taskVsInstall = & $taskVsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($LASTEXITCODE -ne 0) { throw 'Visual Studio discovery failed.' }
    $taskVsInstall = $taskVsInstall | Select-Object -First 1
}
if (!$taskVsInstall) {
    foreach ($taskEdition in @('BuildTools', 'Community', 'Professional', 'Enterprise')) {
        $taskCandidate = Join-Path $env:ProgramFiles "Microsoft Visual Studio\2022\$taskEdition"
        if (Test-Path -LiteralPath (Join-Path $taskCandidate 'Common7\Tools\VsDevCmd.bat')) {
            $taskVsInstall = $taskCandidate
            break
        }
    }
}
if (!$taskVsInstall) { throw 'Install Visual Studio with Desktop development with C++ and a Windows SDK.' }
$taskVsCommand = Join-Path $taskVsInstall 'Common7\Tools\VsDevCmd.bat'
if (!(Test-Path -LiteralPath $taskVsCommand)) { throw "Missing Visual Studio developer shell: $taskVsCommand" }

# cmd is used only to obtain the vendor-provided environment, never for file deletion.
$taskEnvironment = & $env:ComSpec /d /c "call `"$taskVsCommand`" -no_logo -arch=x64 -host_arch=x64 >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'Visual Studio x64 environment setup failed. Check the C++ tools and Windows SDK installation.' }
foreach ($taskLine in $taskEnvironment) {
    $taskEquals = $taskLine.IndexOf('=')
    if ($taskEquals -gt 0) {
        [Environment]::SetEnvironmentVariable($taskLine.Substring(0, $taskEquals), $taskLine.Substring($taskEquals + 1), 'Process')
    }
}
foreach ($taskToolFolder in @('CMake\CMake\bin', 'CMake\Ninja')) {
    $taskToolPath = Join-Path $taskVsInstall "Common7\IDE\CommonExtensions\Microsoft\$taskToolFolder"
    if (Test-Path -LiteralPath $taskToolPath) { $env:PATH = "$taskToolPath;$env:PATH" }
}
# Some installations register a newer SDK whose resource/manifest tools were
# not installed. Select the newest complete SDK, rather than a fixed version.
$taskSdkRoots = @($env:WindowsSdkDir, (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10')) | Where-Object { $_ } | Select-Object -Unique
$taskSdkFound = $false
foreach ($taskSdkRoot in $taskSdkRoots) {
    $taskSdkInclude = Join-Path $taskSdkRoot 'Include'
    if (!(Test-Path -LiteralPath $taskSdkInclude)) { continue }
    $taskSdkVersions = Get-ChildItem -LiteralPath $taskSdkInclude -Directory | Where-Object Name -Match '^\d+\.\d+\.\d+\.\d+$' | Sort-Object { [Version]$_.Name } -Descending
    foreach ($taskSdk in $taskSdkVersions) {
        $taskSdkVersion = $taskSdk.Name
        $taskSdkBin = Join-Path $taskSdkRoot "bin\$taskSdkVersion\x64"
        $taskSdkLib = Join-Path $taskSdkRoot "Lib\$taskSdkVersion"
        if (!(Test-Path -LiteralPath "$taskSdkBin\rc.exe") -or !(Test-Path -LiteralPath "$taskSdkBin\mt.exe") -or !(Test-Path -LiteralPath "$($taskSdk.FullName)\um\Windows.h") -or !(Test-Path -LiteralPath "$taskSdkLib\um\x64\kernel32.lib") -or !(Test-Path -LiteralPath "$taskSdkLib\ucrt\x64\ucrt.lib")) { continue }
        $env:PATH = "$taskSdkBin;$env:PATH"
        $env:INCLUDE = "$($taskSdk.FullName)\ucrt;$($taskSdk.FullName)\shared;$($taskSdk.FullName)\um;$($taskSdk.FullName)\winrt;$env:INCLUDE"
        $env:LIB = "$taskSdkLib\ucrt\x64;$taskSdkLib\um\x64;$env:LIB"
        $env:WindowsSdkDir = $taskSdkRoot
        $env:WindowsSDKVersion = "$taskSdkVersion\"
        $taskSdkFound = $true
        break
    }
    if ($taskSdkFound) { break }
}
if (!$taskSdkFound) { throw 'No complete x64 Windows SDK found (headers, libraries, rc.exe and mt.exe are required).' }
if (!(Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'MSVC cl.exe is unavailable after developer shell setup.' }
$env:VSLANG = '1033'
