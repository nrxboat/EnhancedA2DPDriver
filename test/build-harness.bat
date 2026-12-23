@echo off
setlocal

set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
for %%I in ("%~dp0..") do set "PRJ=%%~fI"
set "LDAC=%PRJ%\third_party\libldac"
set "OUT=%PRJ%\test\build"

call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )

if not exist "%OUT%" mkdir "%OUT%"
cd /d "%PRJ%"

echo === compiling avdtp.c ===
cl /nologo /c /W4 /Iinclude src\avdtp.c /Fo"%OUT%\avdtp.obj"
if errorlevel 1 ( echo [FAIL] avdtp.c & exit /b 1 )

echo === compiling a2dp_media.c ===
cl /nologo /c /W4 /Iinclude src\a2dp_media.c /Fo"%OUT%\a2dp_media.obj"
if errorlevel 1 ( echo [FAIL] a2dp_media.c & exit /b 1 )

echo === compiling the harness ===
cl /nologo /c /W3 /Iinclude /I"%LDAC%\inc" test\avdtp_ldac_test.c /Fo"%OUT%\harness.obj"
if errorlevel 1 ( echo [FAIL] harness & exit /b 1 )

echo === linking ===
link /nologo /OUT:"%OUT%\avdtp_ldac_test.exe" ^
   "%OUT%\harness.obj" "%OUT%\avdtp.obj" "%OUT%\a2dp_media.obj" ^
   "%LDAC%\build\ldacBT_enc.lib"
if errorlevel 1 ( echo [FAIL] link & exit /b 1 )

echo [OK] built %OUT%\avdtp_ldac_test.exe
exit /b 0
