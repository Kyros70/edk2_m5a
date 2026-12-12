@echo off
setlocal
title Install power button driver on M5A
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator: long-press, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
certutil -addstore -f Root "%SRC%m5a_test.cer"
certutil -addstore -f TrustedPublisher "%SRC%m5a_test.cer"
for %%n in (sprdpwrkey) do powershell -NoProfile -Command "Get-WindowsDriver -Online -All | Where-Object { $_.OriginalFileName -like '*\%%n.inf' } | ForEach-Object { pnputil /delete-driver $_.Driver /uninstall /force }"
pnputil /add-driver "%SRC%sprdpwrkey.inf" /install
powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS PBUTTONACTION 4
powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS PBUTTONACTION 4
powercfg /setactive SCHEME_CURRENT
echo.
echo Done. Power button action is set to turn off the display.
echo Needs the new UEFI (PWRK device in the DSDT). Reboot, then press power.
echo Log: HKLM\SOFTWARE\SprdPwrKey (EicData, Presses, StartStatus)
pause
exit /b 0
