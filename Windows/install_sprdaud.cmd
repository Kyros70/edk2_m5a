@echo off
setlocal
title Install audio DSP probe driver on M5A
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator: long-press, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
certutil -addstore -f Root "%SRC%m5a_test.cer"
certutil -addstore -f TrustedPublisher "%SRC%m5a_test.cer"
pnputil /add-driver "%SRC%sprdaud.inf" /install
echo.
echo Needs the UEFI with the AUDI ACPI device (SPRD0A03). Reboot, wait 30 seconds, then export HKLM\SOFTWARE\SprdAud:
echo reg export HKLM\SOFTWARE\SprdAud %SRC%sprdaud.reg /y
pause
exit /b 0
