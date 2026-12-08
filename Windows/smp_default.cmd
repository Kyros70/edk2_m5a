@echo off
title M5A: 8-core default, no boot menu, Fast Startup off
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
echo Turning Fast Startup and hibernate off so shutdown is a real shutdown.
powercfg /h off
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power" /v HiberbootEnabled /t REG_DWORD /d 0 /f
echo.
bcdedit /enum {default}
echo.
echo Done. Shut down once (cable unplugged) and tell what happens.
echo To go back to one core run: %~nx0 1
pause
