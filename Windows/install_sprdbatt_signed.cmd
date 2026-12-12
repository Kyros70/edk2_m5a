@echo off
setlocal
title Install sprdbatt (signed) on M5A
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator: long-press, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
echo Trusting the test certificate ...
certutil -addstore -f Root "%SRC%m5a_test.cer"
certutil -addstore -f TrustedPublisher "%SRC%m5a_test.cer"
echo Removing the old registry shortcut ...
reg delete "HKLM\SYSTEM\CurrentControlSet\Control\CriticalDeviceDatabase\acpi#sprd2730" /f
for %%n in (sprdbatt) do powershell -NoProfile -Command "Get-WindowsDriver -Online -All | Where-Object { $_.OriginalFileName -like '*\%%n.inf' } | ForEach-Object { pnputil /delete-driver $_.Driver /uninstall /force }"
echo Installing the driver package ...
pnputil /add-driver "%SRC%sprdbatt.inf" /install
echo.
echo Done. Reboot, then check Device Manager, Batteries.
echo Progress log: C:\X6525_Drivers\batt_trace.txt
pause
exit /b 0
