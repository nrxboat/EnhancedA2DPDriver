@echo off
setlocal

set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
for %%I in ("%~dp0..") do set "PRJ=%%~fI"
set "OUT=%PRJ%\test\build"

call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )

if not exist "%OUT%" mkdir "%OUT%"
cd /d "%PRJ%"

echo === compiling resample_test.c ===
cl /nologo /W4 /Iinclude test\resample_test.c /Fe"%OUT%\resample_test.exe" /Fo"%OUT%\resample_test.obj"
if errorlevel 1 ( echo [FAIL] resample_test & exit /b 1 )

echo === running resample_test ===
"%OUT%\resample_test.exe"
if errorlevel 1 ( echo [FAIL] resample_test run & exit /b 1 )

echo [OK] resample_test passed
exit /b 0
