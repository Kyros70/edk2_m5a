@echo off
setlocal enabledelayedexpansion
title M5A Windows 10 ARM64 auto installer
echo === Freeyond M5A Windows 10 ARM64 auto installer ===
echo (flow from Seuj09/edk2-sprd install_win11.cmd, ESP reformat for 4K sectors)
set WINDRV=
for %%d in (C D E F G H I J K L M N O P Q R T U V W Y Z) do if exist %%d:\install.swm set WINDRV=%%d:
if not defined WINDRV (
  echo ERROR: install.swm not found on any volume.
  goto fail
)
set ESPDRV=S:
if exist S:\EFI\Boot\bootaa64.efi goto espok
dir S:\ >nul 2>&1
if errorlevel 1 (
  echo ESP S: is not readable, formatting FAT32 with the disk sector size ...
  format S: /fs:fat32 /q /y /v:WINESP
  if errorlevel 1 (
    echo ERROR: format S: failed
    goto fail
  )
)
:espok
echo Windows volume: %WINDRV%
echo ESP volume:     %ESPDRV%
echo Applying image, this takes several minutes ...
dism /Apply-Image /ImageFile:%WINDRV%\install.swm /SWMFile:%WINDRV%\install*.swm /Index:1 /ApplyDir:%WINDRV%\
if errorlevel 1 (
  echo ERROR: dism /Apply-Image failed
  goto fail
)
echo Writing boot files to the ESP ...
bcdboot %WINDRV%\Windows /s %ESPDRV% /f UEFI
if errorlevel 1 (
  echo ERROR: bcdboot failed
  goto fail
)
if not exist %ESPDRV%\EFI\Boot mkdir %ESPDRV%\EFI\Boot
copy /y %WINDRV%\Windows\Boot\EFI\bootmgfw.efi %ESPDRV%\EFI\Boot\bootaa64.efi
set BCD=%ESPDRV%\EFI\Microsoft\Boot\BCD
bcdedit /store %BCD% /set {default} numproc @NUMPROC@
bcdedit /store %BCD% /set {default} testsigning on
bcdedit /store %BCD% /set {default} nointegritychecks on
bcdedit /store %BCD% /set {default} highestmode yes
bcdedit /store %BCD% /set {default} bootstatuspolicy IgnoreAllFailures
bcdedit /store %BCD% /set {default} recoveryenabled no
bcdedit /store %BCD% /set {bootmgr} testsigning on
bcdedit /store %BCD% /set {bootmgr} nointegritychecks on
bcdedit /store %BCD% /set {bootmgr} displaybootmenu no
bcdedit /store %BCD% /set {bootmgr} timeout 3
del /q %WINDRV%\install*.swm
(
  ren %WINDRV%\install_win10.cmd install_win10.done
  echo.
  echo ===== INSTALL COMPLETE, rebooting into Windows =====
  for /l %%i in (1,1,300000) do rem
  wpeutil reboot
  exit /b 0
)

:fail
echo.
echo Install did not finish. Screen stays here, take a photo.
set /a N=120*20000
for /l %%i in (1,1,%N%) do rem
exit /b 1
