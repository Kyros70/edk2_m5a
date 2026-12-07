@echo off
setlocal enabledelayedexpansion
title DRIVER DIAG
cls
echo [1/6] DRVLOAD
for %%f in (X:\drivers\*.inf) do (
  echo %%~nxf
  drvload.exe %%f
  echo rc=!errorlevel!
)
ping -n 13 127.0.0.1 >nul
cls
echo [2/6] PNPUTIL add-driver
for %%f in (X:\drivers\*.inf) do (
  echo %%~nxf
  pnputil /add-driver %%f /install
)
ping -n 13 127.0.0.1 >nul
cls
echo [3/6] DISM /image:X:\ forceunsigned
for %%f in (X:\drivers\*.inf) do (
  echo %%~nxf
  dism /image:X:\ /add-driver /driver:%%f /forceunsigned
)
pnputil /scan-devices
ping -n 13 127.0.0.1 >nul
cls
echo [4/6] BCD + SETUPAPI errors
bcdedit /enum {current} | findstr /i "testsign nointegrity"
findstr /i /c:"!!!" X:\Windows\INF\setupapi.dev.log
ping -n 21 127.0.0.1 >nul
cls
echo [5/6] DRIVERS + PROBLEM DEVICES
driverquery | findstr /i "Chipone Sprd"
pnputil /enum-devices /problem
ping -n 13 127.0.0.1 >nul
cls
echo [6/6] TOUCH COUNTERS: touch the screen
for /l %%i in (1,1,12) do (
  ping -n 6 127.0.0.1 >nul
  echo --- %%i
  reg query HKLM\SOFTWARE\ChiponeTouch 2>nul | findstr /i "Stage Frames Fails Reports Resets IrqLevel ReadCmd LastRx Status"
)
echo DONE, setup in 20s
ping -n 21 127.0.0.1 >nul
