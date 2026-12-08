@echo off
setlocal
title Install sprdbatt (Unisoc SC2730 battery) on M5A
echo sprdbatt driver by Seuj09/edk2-sprd, installer for the M5A Windows 10 install
net session >nul 2>&1
if errorlevel 1 (
  echo ERROR: run this as administrator: right click, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
if not exist "%SRC%sprdbatt.sys" (
  echo ERROR: sprdbatt.sys must be in the same folder as this script
  pause
  exit /b 1
)
copy /y "%SRC%sprdbatt.sys" "%SystemRoot%\System32\drivers\sprdbatt.sys"
if errorlevel 1 (
  echo ERROR: copy failed
  pause
  exit /b 1
)
set SVC=HKLM\SYSTEM\CurrentControlSet\Services\sprdbatt
reg add "%SVC%" /v Type /t REG_DWORD /d 1 /f
reg add "%SVC%" /v Start /t REG_DWORD /d 3 /f
reg add "%SVC%" /v ErrorControl /t REG_DWORD /d 1 /f
reg add "%SVC%" /v DisplayName /t REG_SZ /d "Unisoc SC2730 FGU Battery Miniclass Driver" /f
reg add "%SVC%" /v ImagePath /t REG_EXPAND_SZ /d "\SystemRoot\System32\drivers\sprdbatt.sys" /f
set CDD=HKLM\SYSTEM\CurrentControlSet\Control\CriticalDeviceDatabase\acpi#sprd2730
reg add "%CDD%" /v Service /t REG_SZ /d sprdbatt /f
reg add "%CDD%" /v ClassGUID /t REG_SZ /d "{72631E54-78A4-11D0-BCF7-00AA00B7B32A}" /f
reg add "%CDD%" /v Class /t REG_SZ /d Battery /f
echo Re-enumerating the PMIC device ...
pnputil /remove-device "ACPI\SPRD2730\0"
pnputil /scan-devices
echo.
echo Done. Reboot, then check Device Manager: Batteries should list the Unisoc battery.
echo This needs the AK3 build that has the PMI0 (SPRD2730) device in the DSDT.
pause
exit /b 0
