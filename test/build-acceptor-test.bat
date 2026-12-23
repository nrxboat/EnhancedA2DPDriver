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
cl /nologo /c /W4 /Iinclude src\avdtp.c /Fo"%OUT%\avdtp.obj"
if errorlevel 1 ( echo [FAIL] avdtp.c & exit /b 1 )
cl /nologo /c /W4 /Iinclude test\acceptor_test.c /Fo"%OUT%\acceptor_test.obj"
if errorlevel 1 ( echo [FAIL] acceptor_test.c & exit /b 1 )
link /nologo /OUT:"%OUT%\acceptor_test.exe" "%OUT%\acceptor_test.obj" "%OUT%\avdtp.obj"
if errorlevel 1 ( echo [FAIL] link & exit /b 1 )
"%OUT%\acceptor_test.exe"
if errorlevel 1 ( echo [FAIL] acceptor_test run & exit /b 1 )
echo [OK] acceptor_test
exit /b 0
