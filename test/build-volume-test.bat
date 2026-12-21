@echo off
setlocal
set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
for %%I in ("%~dp0..") do set "PRJ=%%~fI"
set "OUT=%PRJ%\test\build"
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )
if not exist "%OUT%" mkdir "%OUT%"
cd /d "%PRJ%"
echo === compiling volume_taper_test.c ===
cl /nologo /W4 /Iinclude test\volume_taper_test.c /Fe"%OUT%\volume_taper_test.exe" /Fo"%OUT%\volume_taper_test.obj"
if errorlevel 1 ( echo [FAIL] volume_taper_test & exit /b 1 )
echo === running volume_taper_test ===
"%OUT%\volume_taper_test.exe"
if errorlevel 1 ( echo [FAIL] volume_taper_test run & exit /b 1 )
echo [OK] volume_taper_test passed
exit /b 0
