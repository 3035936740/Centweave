@echo off
setlocal
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
set "CENTWEAVE_BUILD_EXIT=%ERRORLEVEL%"
if not "%CENTWEAVE_BUILD_EXIT%"=="0" echo Build failed. See the error above and build\logs.
exit /b %CENTWEAVE_BUILD_EXIT%
