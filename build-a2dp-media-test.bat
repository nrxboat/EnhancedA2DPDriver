@echo off
setlocal
set VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )
cd /d "%~dp0"
cl /nologo /W4 /D_CRT_SECURE_NO_WARNINGS /I include /Fobuild\ /Fe:build\a2dp_media_test.exe src\a2dp_media.c src\sbc_tables.c src\sbc_encoder.c test\a2dp_media_test.c
if errorlevel 1 ( echo [FAIL] compile & exit /b 1 )
echo [OK] a2dp_media_test.exe built
