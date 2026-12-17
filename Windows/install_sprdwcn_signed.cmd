@echo off
setlocal
title Install sprdwcn (signed) on M5A
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator: long-press, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
echo Trusting the test certificate ...
certutil -addstore -f Root "%SRC%m5a_test.cer"
certutil -addstore -f TrustedPublisher "%SRC%m5a_test.cer"
if exist "%SRC%wcnmodem.bin" copy /y "%SRC%wcnmodem.bin" "%SystemRoot%\System32\drivers\wcnmodem.bin"
if not exist "%SystemRoot%\System32\drivers\wcnmodem.bin" echo WARNING: %SystemRoot%\System32\drivers\wcnmodem.bin is missing, the driver will do nothing without it.
echo Removing the old driver package ...
for %%n in (sprdwcn) do powershell -NoProfile -Command "Get-WindowsDriver -Online -All | Where-Object { $_.OriginalFileName -like '*\%%n.inf' } | ForEach-Object { pnputil /delete-driver $_.Driver /uninstall /force }"
echo Installing the driver package ...
pnputil /add-driver "%SRC%sprdwcn.inf" /install
echo.
echo Done. Needs the new UEFI (WCN0 device in the DSDT). Reboot.
echo Log: C:\Windows\wifi.log
echo Kill switch: create C:\Windows\System32\drivers\wcn.disable
echo After a hang: create C:\Windows\System32\drivers\wcn.retry to allow one more attempt.
pause
exit /b 0
