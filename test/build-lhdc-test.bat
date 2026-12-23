@echo off
setlocal

set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
for %%I in ("%~dp0..") do set "PRJ=%%~fI"
set "LHDC=%PRJ%\third_party\lhdcv5"
set "OUT=%PRJ%\test\build\lhdcv5"

call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )

if not exist "%OUT%" mkdir "%OUT%"
cd /d "%PRJ%"

set "LFLAGS=/nologo /c /W3 /DLHDCV5_NO_MALLOC=1 /DLHDCV5_MAX_SAMPLE_RATE=192000 /I"%LHDC%\include" /I"%LHDC%\src" /Fo"%OUT%\\""
for %%F in (lhdcv5_api.c lhdcv5_arith.c lhdcv5_bitout.c lhdcv5_cirbuf.c lhdcv5_fft.c lhdcv5_freq.c lhdcv5_header.c lhdcv5_level.c lhdcv5_math.c lhdcv5_process.c lhdcv5_tables.c lhdcv5_workspace.c) do (
    echo === %%F ===
    cl %LFLAGS% "%LHDC%\src\%%F"
    if errorlevel 1 ( echo [FAIL] %%F & exit /b 1 )
)

echo === lhdc_test.c ===
cl /nologo /c /W4 /DLHDCV5_NO_MALLOC=1 /DLHDCV5_MAX_SAMPLE_RATE=192000 /I"%LHDC%\include" test\lhdc_test.c /Fo"%OUT%\lhdc_test.obj"
if errorlevel 1 ( echo [FAIL] lhdc_test.c & exit /b 1 )

echo === archive/link ===
lib /nologo /OUT:"%OUT%\lhdcv5.lib" ^
    "%OUT%\lhdcv5_api.obj" "%OUT%\lhdcv5_arith.obj" "%OUT%\lhdcv5_bitout.obj" ^
    "%OUT%\lhdcv5_cirbuf.obj" "%OUT%\lhdcv5_fft.obj" "%OUT%\lhdcv5_freq.obj" ^
    "%OUT%\lhdcv5_header.obj" "%OUT%\lhdcv5_level.obj" "%OUT%\lhdcv5_math.obj" ^
    "%OUT%\lhdcv5_process.obj" "%OUT%\lhdcv5_tables.obj" "%OUT%\lhdcv5_workspace.obj"
if errorlevel 1 ( echo [FAIL] lib & exit /b 1 )
link /nologo /OUT:"%PRJ%\test\build\lhdc_test.exe" ^
    "%OUT%\lhdc_test.obj" "%OUT%\lhdcv5.lib"
if errorlevel 1 ( echo [FAIL] link & exit /b 1 )

echo [OK] built %PRJ%\test\build\lhdc_test.exe
exit /b 0
