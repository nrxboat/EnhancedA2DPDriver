@echo off
rem ===========================================================================
rem build-analyze.bat — MSVC static analyzer (/analyze) over every source the
rem driver compiles.  Supersedes build-analyze2.bat, which had a wrong include
rem path (`..\..\include` from driver\, so A2dpSession.cpp never compiled), an
rem unconditional `exit /b 0` that hid the failure, and a leftover /GS-.
rem ===========================================================================
setlocal
set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
set "KITS=C:\Program Files (x86)\Windows Kits\10"
set "INC=%KITS%\Include\10.0.26100.0"
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )

cd /d "%~dp0"
if not exist build\analyze mkdir build\analyze

rem /I"..\include": from driver\, the portable sources live in ..\include.
rem No /GS- here either: analysis should see the same code generation as the
rem production build.  Vendored libldac (..\third_party\libldac) is
rem compiled into the driver but not analyzed, matching its exclusion from
rem the project audit.  This script runs from driver\, so libldac is two
rem levels up (driver\build-driver.bat runs from driver\build and uses three).
set "LDAC=..\third_party\libldac"
set "LHDC=..\third_party\lhdcv5"
set KFLAGS=/nologo /c /W4 /GR- /kernel /analyze /D_WIN64 /DAMD64 /D_AMD64_ /DWIN32=100 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DWINVER=0x0A00 /I"%INC%\km" /I"%INC%\shared" /I"..\include" /I"%LDAC%\inc" /I"%LHDC%\include" /Fo"build\analyze\\"

for %%F in (Adapter.cpp MiniportWaveRT.cpp MiniportTopology.cpp VhfButtons.cpp guids.cpp BthTransport.cpp A2dpSession.cpp AvrcpSession.cpp BthDiag.cpp AudioPump.cpp) do (
    echo === %%F ===
    cl %KFLAGS% %%F
    if errorlevel 1 ( echo [FAIL] %%F & exit /b 1 )
)

echo === LdacSupport.c ===
cl %KFLAGS% "LdacSupport.c"
if errorlevel 1 ( echo [FAIL] LdacSupport.c & exit /b 1 )

echo === avdtp.c ===
cl %KFLAGS% "..\src\avdtp.c"
if errorlevel 1 ( echo [FAIL] avdtp.c & exit /b 1 )

echo === avrcp.c ===
cl %KFLAGS% "..\src\avrcp.c"
if errorlevel 1 ( echo [FAIL] avrcp.c & exit /b 1 )

echo === sbc_tables.c / sbc_encoder.c / a2dp_media.c ===
cl %KFLAGS% "..\src\sbc_tables.c"
if errorlevel 1 ( echo [FAIL] sbc_tables.c & exit /b 1 )
cl %KFLAGS% "..\src\sbc_encoder.c"
if errorlevel 1 ( echo [FAIL] sbc_encoder.c & exit /b 1 )
cl %KFLAGS% "..\src\a2dp_media.c"
if errorlevel 1 ( echo [FAIL] a2dp_media.c & exit /b 1 )

echo [OK] analyzer pass complete
exit /b 0
