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

echo === compiling avrcp.c ===
cl /nologo /c /W4 /Iinclude src\avrcp.c /Fo"%OUT%\avrcp.obj"
if errorlevel 1 ( echo [FAIL] avrcp.c & exit /b 1 )

echo === compiling avrcp_test.c ===
cl /nologo /W4 /Iinclude test\avrcp_test.c "%OUT%\avrcp.obj" /Fe"%OUT%\avrcp_test.exe" /Fo"%OUT%\avrcp_test.obj"
if errorlevel 1 ( echo [FAIL] avrcp_test & exit /b 1 )

echo === running avrcp_test ===
"%OUT%\avrcp_test.exe"
if errorlevel 1 ( echo [FAIL] avrcp_test run & exit /b 1 )

echo [OK] avrcp_test passed
exit /b 0
