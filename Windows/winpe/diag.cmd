@echo off
setlocal enabledelayedexpansion
title DRIVER DIAG
echo ===== DRVLOAD =====
for %%f in (X:\drivers\*.inf) do (
  echo %%~nxf
  drvload.exe %%f
  echo rc=!errorlevel!
)
echo ===== BCD =====
bcdedit /enum {current} | findstr /i "testsign nointegrity"
echo ===== SETUPAPI =====
findstr /i /c:"!!!" /c:"ChiponeTouch" /c:"SprdUfs" X:\Windows\INF\setupapi.dev.log
echo ===== DRIVERS =====
driverquery | findstr /i "Chipone Sprd"
echo ===== DEVICES (problem) =====
pnputil /enum-devices /problem
echo ===== TOUCH COUNTERS: touch the screen =====
for /l %%i in (1,1,12) do (
  ping -n 6 127.0.0.1 >nul
  echo --- %%i
  reg query HKLM\SOFTWARE\ChiponeTouch 2>nul | findstr /i "Stage Frames Fails Reports Resets IrqLevel ReadCmd LastRx Status"
)
echo ===== DONE, setup in 30s =====
ping -n 30 127.0.0.1 >nul
