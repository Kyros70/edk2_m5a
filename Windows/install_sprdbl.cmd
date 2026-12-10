@echo off
setlocal
title Install backlight (brightness slider) driver on M5A
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator: long-press, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
certutil -addstore -f Root "%SRC%m5a_test.cer"
certutil -addstore -f TrustedPublisher "%SRC%m5a_test.cer"
pnputil /add-driver "%SRC%sprdbl.inf" /install
pnputil /add-device ROOT\SPRDBL\0000 /hardwareid ROOT\SPRDBL
echo.
echo Done. Reboot, then open Settings - System - Display: the brightness slider should be there.
echo Check: powershell -c "Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorBrightness"
pause
exit /b 0
