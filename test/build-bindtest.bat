@echo off
setlocal enabledelayedexpansion

set "WDK=C:\Program Files (x86)\Windows Kits\10"
set "WDKVER=10.0.26100.0"
set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)

call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )

cd /d "%~dp0"

echo === compiling bindtest.c ===
cl /nologo /c /W4 /GS ^
   /D_AMD64_ /DAMD64 /D_WIN64 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C ^
   /I"%WDK%\Include\%WDKVER%\km" ^
   /I"%WDK%\Include\%WDKVER%\shared" ^
   bindtest.c /Fo:bindtest.obj
if errorlevel 1 ( echo [FAIL] compile & exit /b 1 )

echo === linking bindtest.sys ===
link /nologo /DRIVER:WDM /SUBSYSTEM:NATIVE /MACHINE:X64 /ENTRY:GsDriverEntry ^
   /OUT:bindtest.sys bindtest.obj ^
   /LIBPATH:"%WDK%\Lib\%WDKVER%\km\x64" ^
   BufferOverflowK.lib ntoskrnl.lib
if errorlevel 1 ( echo [FAIL] link & exit /b 1 )

echo [OK] bindtest.sys built
dir /b bindtest.sys
exit /b 0
