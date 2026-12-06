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
echo ===== DEVICES =====
pnputil /enum-devices /problem
echo ===== DONE, setup in 120s =====
ping -n 120 127.0.0.1 >nul
