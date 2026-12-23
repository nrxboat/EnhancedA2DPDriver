@echo off
setlocal

set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
for %%I in ("%~dp0..\third_party\libldac") do set "LDAC=%%~fI"
set "OUT=%LDAC%\build"

call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )

if not exist "%OUT%" mkdir "%OUT%"
cd /d "%LDAC%"

echo === compiling ldaclib.c ===
cl /nologo /c /W3 /I"%~dp0shims" /Iinc /Isrc /FI"%~dp0msvc_compat.h" src\ldaclib.c /Fo"%OUT%\ldaclib.obj" /Fd"%OUT%\libldac.pdb"
if errorlevel 1 ( echo [FAIL] ldaclib.c & exit /b 1 )

echo === compiling ldacBT.c ===
cl /nologo /c /W3 /I"%~dp0shims" /Iinc /Isrc /FI"%~dp0msvc_compat.h" src\ldacBT.c /Fo"%OUT%\ldacBT.obj" /Fd"%OUT%\libldac.pdb"
if errorlevel 1 ( echo [FAIL] ldacBT.c & exit /b 1 )

echo === archiving ldacBT_enc.lib ===
lib /nologo /OUT:"%OUT%\ldacBT_enc.lib" "%OUT%\ldaclib.obj" "%OUT%\ldacBT.obj"
if errorlevel 1 ( echo [FAIL] lib & exit /b 1 )

echo [OK] built libldac (encoder only)
dir /b "%OUT%"
exit /b 0
