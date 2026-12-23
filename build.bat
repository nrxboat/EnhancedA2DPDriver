@echo off
setlocal
set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 (
  echo [FAIL] VsDevCmd.bat returned %errorlevel%
  exit /b 1
)
where cl.exe >nul 2>&1
if errorlevel 1 (
  echo [FAIL] cl.exe not on PATH after VsDevCmd
  exit /b 1
)
echo [OK] compiler environment ready

cd /d "%~dp0"

cl /nologo /c /W4 /I include src\avdtp.c /Fobuild\avdtp.obj
if errorlevel 1 ( echo [FAIL] avdtp.c & exit /b 1 )

cl /nologo /c /W4 /I include src\sbc_tables.c /Fobuild\sbc_tables.obj
if errorlevel 1 ( echo [FAIL] sbc_tables.c & exit /b 1 )

cl /nologo /c /W4 /I include src\sbc_encoder.c /Fobuild\sbc_encoder.obj
if errorlevel 1 ( echo [FAIL] sbc_encoder.c & exit /b 1 )

cl /nologo /c /W4 /I include src\a2dp_media.c /Fobuild\a2dp_media.obj
if errorlevel 1 ( echo [FAIL] a2dp_media.c & exit /b 1 )

echo [OK] all translation units compiled clean at /W4
exit /b 0
