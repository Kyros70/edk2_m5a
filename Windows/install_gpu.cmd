@echo off
setlocal
title Install M5A Mali-G57 GPU driver (binds automatically)
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator: long-press, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
echo Removing any old Mali driver packages ...
for %%n in (maliwddm malivop) do powershell -NoProfile -Command "Get-WindowsDriver -Online -All | Where-Object { $_.OriginalFileName -like '*\%%n.inf' } | ForEach-Object { pnputil /delete-driver $_.Driver /uninstall /force }"
bcdedit /set testsigning on
certutil -addstore -f Root "%SRC%m5a-gpu-test.cer"
certutil -addstore -f TrustedPublisher "%SRC%m5a-gpu-test.cer"
echo Installing the new driver and binding it to the GPU ...
pnputil /add-driver "%SRC%driver\maliwddm.inf" /install
pnputil /scan-devices
echo.
echo Done. The driver is bound to the GPU; the screen may go black now.
echo Restart normally (Start, Power, Restart), do not hold the power key.
echo If the screen stays black after that, wait 5 minutes before holding the power key.
pause
exit /b 0
