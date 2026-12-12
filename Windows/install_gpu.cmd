@echo off
setlocal
title Install M5A Mali-G57 GPU driver
net session >nul 2>&1
if errorlevel 1 (
  echo Run this as administrator: long-press, Run as administrator
  pause
  exit /b 1
)
set SRC=%~dp0
bcdedit /set testsigning on
certutil -addstore -f Root "%SRC%m5a-gpu-test.cer"
certutil -addstore -f TrustedPublisher "%SRC%m5a-gpu-test.cer"
for %%n in (maliwddm malivop) do powershell -NoProfile -Command "Get-WindowsDriver -Online -All | Where-Object { $_.OriginalFileName -like '*\%%n.inf' } | ForEach-Object { pnputil /delete-driver $_.Driver /uninstall /force }"
pnputil /add-driver "%SRC%driver\maliwddm.inf" /install
pnputil /add-driver "%SRC%driver\malivop.inf" /install
echo.
echo Done. Reboot. If the screen stays black, the driver falls back by itself on the next boot (see tools\wddm-probe.cmd).
pause
exit /b 0
