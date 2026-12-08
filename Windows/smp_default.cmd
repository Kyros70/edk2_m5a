@echo off
title M5A: make the SMP entry the permanent default
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator.
  pause
  exit /b 1
)
set N=%1
if "%N%"=="" set N=8
echo Setting numproc %N% on the default boot entry, no boot menu.
bcdedit /deletevalue {bootmgr} bootsequence >nul 2>&1
bcdedit /set {default} numproc %N%
bcdedit /set {bootmgr} displaybootmenu no
bcdedit /set {bootmgr} timeout 0
echo.
bcdedit /enum {default}
echo.
echo Done. Reboot. To go back to one core run: %~nx0 1
pause
