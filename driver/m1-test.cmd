@echo off
rem ============================================================================
rem m1-test.cmd — launcher for the M1 runtime acceptance test phases.
rem
rem Double-click usage: runs with default phase "status" (read-only).
rem Command-line usage:  m1-test.cmd prepare | observe | cleanup | status
rem
rem It re-launches itself elevated (UAC) when needed, so every phase runs in an
rem elevated PowerShell with a transcript at driver\build\m1-<phase>.log.
rem
rem Order:  prepare  ->  reboot  ->  observe  ->  ...  ->  cleanup  ->  reboot
rem
rem WARNING: test signing stays ON until "cleanup" and a reboot.  Do not leave
rem the machine in that state.
rem ============================================================================
setlocal
set "PHASE=%~1"
if "%PHASE%"=="" set "PHASE=status"

net session >nul 2>&1
if %errorlevel%==0 goto :run

echo Requesting elevation for phase "%PHASE%"...
powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -ArgumentList '%PHASE%' -Verb RunAs"
exit /b 0

:run
echo === running phase "%PHASE%" (elevated) ===
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0run-m1-test.ps1" -Phase "%PHASE%"
echo.
echo Transcript: %~dp0build\m1-%PHASE%.log
pause
exit /b 0
