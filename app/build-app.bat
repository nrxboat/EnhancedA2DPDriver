@echo off
rem Build the EadA2dp configuration app (WinUI 3, unpackaged, self-contained).
rem Output: app\EadConfig\bin\x64\Release\net8.0-windows10.0.19041.0\win-x64\EadConfig.exe
setlocal
cd /d "%~dp0EadConfig"
dotnet build -c Release -p:Platform=x64
if errorlevel 1 ( echo [FAIL] dotnet build & exit /b 1 )
echo [OK] built bin\x64\Release\net8.0-windows10.0.19041.0\win-x64\EadConfig.exe
exit /b 0
