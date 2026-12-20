@echo off
setlocal
set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )
cd /d "%~dp0.."
if not exist test\build mkdir test\build
cl /nologo /W4 /Iinclude /Fotest\build\ /Fe:test\build\ioctl_contract_test.exe test\ioctl_contract_test.c
if errorlevel 1 ( echo [FAIL] compile & exit /b 1 )
echo [OK] test\build\ioctl_contract_test.exe
exit /b 0
