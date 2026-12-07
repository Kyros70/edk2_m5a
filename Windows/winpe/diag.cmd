@echo off
setlocal enabledelayedexpansion
title DRIVER DIAG
cls
echo [1/4] SERVICES
sc query ChiponeTouch | findstr /i "SERVICE_NAME STATE"
sc query SprdUfs | findstr /i "SERVICE_NAME STATE"
ping -n 13 127.0.0.1 >nul
cls
echo [2/4] DEVICES SPRD / HID
pnputil /enum-devices /connected | findstr /i "SPRD HID Instance Status Driver"
ping -n 21 127.0.0.1 >nul
cls
echo [3/4] PROBLEM DEVICES
pnputil /enum-devices /problem
ping -n 13 127.0.0.1 >nul
cls
echo [4/4] TOUCH COUNTERS: touch the screen
for /l %%i in (1,1,12) do (
  ping -n 6 127.0.0.1 >nul
  echo --- %%i
  reg query HKLM\SOFTWARE\ChiponeTouch 2>nul | findstr /i "Stage Frames Fails Reports Resets IrqLevel ReadCmd LastRx Status"
)
echo DONE, setup in 20s
ping -n 21 127.0.0.1 >nul
