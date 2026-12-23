@echo off
setlocal
set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
for %%I in ("%~dp0..") do set "PRJ=%%~fI"
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )
cd /d "%PRJ%"
if not exist test\build mkdir test\build
cl /nologo /c /W4 /Iinclude src\avdtp.c /Fo"test\build\avdtp.obj"
if errorlevel 1 ( echo [FAIL] avdtp.c & exit /b 1 )
cl /nologo /W4 /Iinclude test\acceptor_test.c test\build\avdtp.obj /Fe:test\build\acceptor_test.exe
if errorlevel 1 ( echo [FAIL] acceptor_test & exit /b 1 )
test\build\acceptor_test.exe
if errorlevel 1 ( echo [FAIL] acceptor_test run & exit /b 1 )
echo [OK] acceptor_test
exit /b 0
