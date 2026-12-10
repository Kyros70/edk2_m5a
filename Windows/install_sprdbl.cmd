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
set PS=powershell
if exist "%SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe" set PS=%SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe
"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%SRC%install_sprdbl_device.ps1"
echo.
echo Done. Reboot, then open Settings - System - Display: the brightness slider should be there.
echo Check: powershell -c "Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorBrightness"
pause
exit /b 0
