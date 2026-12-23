@echo off
rem ============================================================================
rem build-driver.bat — compile and link EadA2dp.sys.
rem
rem Direct cl/link against the WDK kernel headers and libraries (the WDK has
rem no Visual Studio integration on this machine; see HANDOFF.md).  Same
rem approach as the user-mode build.bat, with kernel-mode flags.
rem
rem Output: driver\build\EadA2dp.sys
rem ============================================================================
setlocal

set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community"
if not exist "%VSDIR%\Common7\Tools\VsDevCmd.bat" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  if exist "%VSWHERE%" for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
)
set "KITS=C:\Program Files (x86)\Windows Kits\10"
set "INC=%KITS%\Include\10.0.26100.0"
set "KMLIB=%KITS%\Lib\10.0.26100.0\km\x64"
set "LDAC=..\..\third_party\libldac"
set "LHDC=..\..\third_party\lhdcv5"

call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo >nul 2>&1
if errorlevel 1 ( echo [FAIL] VsDevCmd & exit /b 1 )

cd /d "%~dp0"
if not exist build mkdir build
pushd build

rem NTDDI_VERSION = NTDDI_WIN10_NI (0x0A00000C) so the WaveRT notification
rem interfaces and EX_TIMER are all in scope.
rem
rem Optional argument -diag compiles the bring-up diagnostic (BthDiag.h):
rem the session records its last AVDTP step in the driver's service key.
rem Production builds pass nothing and contain only no-op diag macros.
set "DIAGFLAG="
if /I "%~1"=="-diag" set "DIAGFLAG=/DEAD_BRINGUP_DIAG=1"

set KFLAGS=/nologo /c /W4 /GR- /kernel /D_WIN64 /DAMD64 /D_AMD64_ /DWIN32=100 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DWINVER=0x0A00 %DIAGFLAG% /I"%INC%\km" /I"%INC%\shared" /I"..\..\include" /I"%LDAC%\inc" /I"%LHDC%\include"

echo === Adapter.cpp ===
cl %KFLAGS% "..\Adapter.cpp"
if errorlevel 1 ( popd & echo [FAIL] Adapter.cpp & exit /b 1 )

echo === MiniportWaveRT.cpp ===
cl %KFLAGS% "..\MiniportWaveRT.cpp"
if errorlevel 1 ( popd & echo [FAIL] MiniportWaveRT.cpp & exit /b 1 )

echo === MiniportTopology.cpp ===
cl %KFLAGS% "..\MiniportTopology.cpp"
if errorlevel 1 ( popd & echo [FAIL] MiniportTopology.cpp & exit /b 1 )

echo === VhfButtons.cpp ===
cl %KFLAGS% "..\VhfButtons.cpp"
if errorlevel 1 ( popd & echo [FAIL] VhfButtons.cpp & exit /b 1 )

echo === guids.cpp ===
cl %KFLAGS% "..\guids.cpp"
if errorlevel 1 ( popd & echo [FAIL] guids.cpp & exit /b 1 )

echo === BthTransport.cpp ===
cl %KFLAGS% "..\BthTransport.cpp"
if errorlevel 1 ( popd & echo [FAIL] BthTransport.cpp & exit /b 1 )

echo === A2dpSession.cpp ===
cl %KFLAGS% "..\A2dpSession.cpp"
if errorlevel 1 ( popd & echo [FAIL] A2dpSession.cpp & exit /b 1 )

echo === AvrcpSession.cpp ===
cl %KFLAGS% "..\AvrcpSession.cpp"
if errorlevel 1 ( popd & echo [FAIL] AvrcpSession.cpp & exit /b 1 )

echo === BthDiag.cpp ===
cl %KFLAGS% "..\BthDiag.cpp"
if errorlevel 1 ( popd & echo [FAIL] BthDiag.cpp & exit /b 1 )

echo === AudioPump.cpp ===
cl %KFLAGS% "..\AudioPump.cpp"
if errorlevel 1 ( popd & echo [FAIL] AudioPump.cpp & exit /b 1 )

echo === src\sbc_tables.c (kernel mode) ===
cl %KFLAGS% "..\..\src\sbc_tables.c"
if errorlevel 1 ( popd & echo [FAIL] sbc_tables.c & exit /b 1 )

echo === src\sbc_encoder.c (kernel mode) ===
cl %KFLAGS% "..\..\src\sbc_encoder.c"
if errorlevel 1 ( popd & echo [FAIL] sbc_encoder.c & exit /b 1 )

echo === src\a2dp_media.c (kernel mode) ===
cl %KFLAGS% "..\..\src\a2dp_media.c"
if errorlevel 1 ( popd & echo [FAIL] a2dp_media.c & exit /b 1 )

echo === avdtp.c (kernel-mode compile check of the signalling layer) ===
cl /nologo /c /W4 /kernel /D_WIN64 /DAMD64 /D_AMD64_ /DWIN32=100 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DWINVER=0x0A00 /I"%INC%\km" /I"%INC%\shared" /I"..\..\include" "..\..\src\avdtp.c"
if errorlevel 1 ( popd & echo [FAIL] avdtp.c & exit /b 1 )

echo === avrcp.c (kernel-mode compile check of AVCTP/AVRCP framing) ===
cl /nologo /c /W4 /kernel /D_WIN64 /DAMD64 /D_AMD64_ /DWIN32=100 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DWINVER=0x0A00 /I"%INC%\km" /I"%INC%\shared" /I"..\..\include" "..\..\src\avrcp.c"
if errorlevel 1 ( popd & echo [FAIL] avrcp.c & exit /b 1 )

echo === LdacSupport.c (malloc/calloc/free + CRT stubs for libldac) ===
cl %KFLAGS% "..\LdacSupport.c"
if errorlevel 1 ( popd & echo [FAIL] LdacSupport.c & exit /b 1 )

rem Vendored libldac (Sony, Apache-2.0).  Compiled WITHOUT modifying the
rem upstream sources: test\shims\unistd.h satisfies a vestigial include and
rem test\msvc_compat.h maps __attribute__((unused)).  The two suppressed
rem warnings are the library's own double->float constant initialisers
rem (C4305/C4244); they are not touched upstream.
set "LDACFLAGS=/nologo /c /W3 /GR- /kernel /D_WIN64 /DAMD64 /D_AMD64_ /DWIN32=100 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DWINVER=0x0A00 /I"%INC%\km" /I"%INC%\shared" /I"%LDAC%\inc" /I"%LDAC%\src" /I"..\..\test\shims" /FI"..\..\test\msvc_compat.h" /wd4305 /wd4244"

echo === src\ldaclib.c (vendored libldac, kernel mode) ===
cl %LDACFLAGS% "%LDAC%\src\ldaclib.c"
if errorlevel 1 ( popd & echo [FAIL] ldaclib.c & exit /b 1 )

echo === src\ldacBT.c (vendored libldac, kernel mode) ===
cl %LDACFLAGS% "%LDAC%\src\ldacBT.c"
if errorlevel 1 ( popd & echo [FAIL] ldacBT.c & exit /b 1 )

rem Vendored LHDC V5 encoder (Savitech/HWA, Apache-2.0, KISS FFT BSD-3).
rem Compiled WITHOUT modifying the upstream sources.  LHDCV5_NO_MALLOC strips
rem the malloc wrappers (the driver allocates the context in non-paged pool);
rem LHDCV5_MAX_SAMPLE_RATE=192000 covers 44.1/48/96/192 kHz; the context is
rem ~117 KB of non-paged pool per configured stream.
set "LHDCFLAGS=/nologo /c /W3 /GR- /kernel /D_WIN64 /DAMD64 /D_AMD64_ /DWIN32=100 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DWINVER=0x0A00 /DLHDCV5_NO_MALLOC=1 /DLHDCV5_MAX_SAMPLE_RATE=192000 /I"%INC%\km" /I"%INC%\shared" /I"%LHDC%\include" /I"%LHDC%\src""

for %%F in (lhdcv5_api.c lhdcv5_arith.c lhdcv5_bitout.c lhdcv5_cirbuf.c lhdcv5_fft.c lhdcv5_freq.c lhdcv5_header.c lhdcv5_level.c lhdcv5_math.c lhdcv5_process.c lhdcv5_tables.c lhdcv5_workspace.c) do (
    echo === third_party\lhdcv5\src\%%F kernel mode ===
    cl %LHDCFLAGS% "%LHDC%\src\%%F"
    if errorlevel 1 ( popd & echo [FAIL] %%F & exit /b 1 )
)

echo === link ===
rem The km-folder libs (ntoskrnl.lib, ks.lib) are umbrella libraries whose
rem real imports arrive through /DEFAULTLIB directives inside the archives.
rem A bare /NODEFAULTLIB would suppress those too, so only the C runtime is
rem excluded by name.
link /nologo /DRIVER /SUBSYSTEM:NATIVE /ENTRY:DriverEntry /OUT:EadA2dp.sys ^
    /NODEFAULTLIB:libcmt.lib /NODEFAULTLIB:libcpmt.lib /NODEFAULTLIB:msvcrt.lib ^
    /NODEFAULTLIB:oldnames.lib /NODEFAULTLIB:libucrt.lib /NODEFAULTLIB:libvcruntime.lib ^
    /LIBPATH:"%KMLIB%" ^
    Adapter.obj MiniportWaveRT.obj MiniportTopology.obj VhfButtons.obj guids.obj avdtp.obj avrcp.obj ^
    BthTransport.obj A2dpSession.obj AvrcpSession.obj BthDiag.obj AudioPump.obj ^
    sbc_encoder.obj sbc_tables.obj a2dp_media.obj LdacSupport.obj ^
    ldaclib.obj ldacBT.obj ^
    lhdcv5_api.obj lhdcv5_arith.obj lhdcv5_bitout.obj lhdcv5_cirbuf.obj ^
    lhdcv5_fft.obj lhdcv5_freq.obj lhdcv5_header.obj lhdcv5_level.obj ^
    lhdcv5_math.obj lhdcv5_process.obj lhdcv5_tables.obj lhdcv5_workspace.obj ^
    ntoskrnl.lib wdm.lib portcls.lib ks.lib ksguid.lib wdmguid.lib stdunk.lib bufferoverflowk.lib libcntpr.lib wdmsec.lib vhfkm.lib
if errorlevel 1 ( popd & echo [FAIL] link & exit /b 1 )

popd
echo [OK] built driver\build\EadA2dp.sys
exit /b 0
