@echo off
setlocal
title Install M5A drivers
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator: long-press, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
certutil -addstore -f Root "%SRC%m5a_test.cer"
certutil -addstore -f TrustedPublisher "%SRC%m5a_test.cer"
reg delete "HKLM\SYSTEM\CurrentControlSet\Control\CriticalDeviceDatabase\acpi#sprd2730" /f >nul 2>&1
for %%n in (ChiponeTouch sprdbatt sprdpwrkey sprdaud sprdwcn) do powershell -NoProfile -Command "Get-WindowsDriver -Online -All | Where-Object { $_.OriginalFileName -like '*\%%n.inf' } | ForEach-Object { pnputil /delete-driver $_.Driver /uninstall /force }"
for %%n in (ChiponeTouch SprdUfs sprdbatt sprdpwrkey sprdaud sprdwcn) do if exist "%SRC%%n.inf" pnputil /add-driver "%SRC%%n.inf" /install
echo.
echo Done. Reboot.
pause
exit /b 0
