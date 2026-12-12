@echo off
setlocal
title Install M5A Mali-G57 GPU driver (binds after reboot)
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
echo Staging the new driver. It is only added to the driver store, not bound, so the screen does not switch now ...
pnputil /add-driver "%SRC%driver\maliwddm.inf"
echo.
echo Done. The driver binds to the GPU on the next boot.
echo Do not force a reboot. Restart normally (Start, Power, Restart).
echo If the screen stays black after that, wait 5 minutes before holding the power key.
pause
exit /b 0
