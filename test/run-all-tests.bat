@echo off
setlocal
for %%I in ("%~dp0..") do set "PRJ=%%~fI"
cd /d "%PRJ%"

echo === libldac ===
call test\build-libldac.bat || exit /b 1

echo === avdtp_ldac_test ===
call test\build-harness.bat || exit /b 1
test\build\avdtp_ldac_test.exe || exit /b 1

echo === acceptor_test ===
call test\build-acceptor-test.bat || exit /b 1

echo === avrcp_test ===
call test\build-avrcp-test.bat || exit /b 1

echo === resample_test ===
call test\build-resample-test.bat || exit /b 1

echo === volume_taper_test ===
call test\build-volume-test.bat || exit /b 1

echo === ioctl_contract_test ===
call test\build-ioctl-test.bat || exit /b 1
test\build\ioctl_contract_test.exe || exit /b 1

echo === lhdc_test ===
call test\build-lhdc-test.bat || exit /b 1
test\build\lhdc_test.exe || exit /b 1

echo === sbc_test ===
call build-sbc-test.bat || exit /b 1
build\sbc_test.exe || exit /b 1

echo === a2dp_media_test ===
call build-a2dp-media-test.bat || exit /b 1
build\a2dp_media_test.exe || exit /b 1

echo [OK] all user-mode tests passed
exit /b 0
