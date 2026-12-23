@echo off
setlocal
set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )
cd /d "%~dp0"
cl /nologo /W4 /D_CRT_SECURE_NO_WARNINGS /I include /Fobuild\ /Fe:build\sbc_test.exe src\sbc_tables.c src\sbc_encoder.c test\sbc_test.c
if errorlevel 1 ( echo [FAIL] compile & exit /b 1 )
echo [OK] sbc_test.exe built
