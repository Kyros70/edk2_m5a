@echo off
setlocal enabledelayedexpansion
title Offline install of the M5A Mali-G57 GPU driver (run in WinPE)
set SRC=%~dp0
set W=%1
if "%W%"=="" (
  for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%d:\Windows\System32\config\SYSTEM if "!W!"=="" set W=%%d:
)
if "%W%"=="" (
  echo ERROR: no Windows install found. Run: install_gpu_offline.cmd D:
  pause
  exit /b 1
)
set W=%W::=%:
echo Windows found on %W%
echo Removing old Mali driver packages from the offline image ...
set PUB=
for /f "tokens=1,* delims=:" %%a in ('dism /Image:%W%\ /Get-Drivers /All /English') do (
  set K=%%a
  if /i "!K:~0,14!"=="Published Name" for /f "tokens=*" %%p in ("%%b") do set PUB=%%p
  if /i "!K:~0,18!"=="Original File Name" (
    echo %%b | findstr /i "\\maliwddm.inf \\malivop.inf" >nul
    if not errorlevel 1 if not "!PUB!"=="" dism /Image:%W%\ /Remove-Driver /Driver:!PUB!
  )
)
echo Adding the new driver ...
dism /Image:%W%\ /Add-Driver /Driver:"%SRC%driver\maliwddm.inf" /ForceUnsigned
echo.
echo Done. Remove the WinPE media and boot Windows normally.
pause
exit /b 0
