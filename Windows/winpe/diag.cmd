@echo off
setlocal enabledelayedexpansion
title DRIVER DIAG
cls
echo [1/5] SERVICE + CRITICAL DEVICE DB
reg query HKLM\SYSTEM\CurrentControlSet\Services\ChiponeTouch /v Start
reg query HKLM\SYSTEM\CurrentControlSet\Services\ChiponeTouch /v ImagePath
reg query HKLM\SYSTEM\CurrentControlSet\Control\CriticalDeviceDatabase\acpi#sprd9916
if exist X:\Windows\System32\drivers\ChiponeTouch.sys (echo sys present) else (echo sys MISSING)
call :sleep 15
cls
echo [2/5] ENUM ACPI SPRD9916
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\SPRD9916 /s
call :sleep 20
cls
echo [3/5] PNPUTIL CONNECTED
pnputil /enum-devices /connected | findstr /i "SPRD HID Chipone Status"
call :sleep 20
cls
echo [4/5] PROBLEM DEVICES
pnputil /enum-devices /problem
call :sleep 15
cls
:loop
echo [5/5] TOUCH COUNTERS: touch the screen
reg query HKLM\SOFTWARE\ChiponeTouch 2>nul
call :sleep 5
cls
goto loop

:sleep
set /a S=%1
if exist "%SystemRoot%\System32\timeout.exe" (
  timeout /t %S% /nobreak >nul
  goto :eof
)
if exist "%SystemRoot%\System32\choice.exe" (
  choice /t %S% /d y /n >nul
  goto :eof
)
set /a N=%S%*20000
for /l %%i in (1,1,%N%) do rem
goto :eof
