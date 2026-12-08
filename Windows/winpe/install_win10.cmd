@echo off
setlocal enabledelayedexpansion
title M5A Windows 10 ARM64 auto installer
echo === Freeyond M5A Windows 10 ARM64 auto installer ===
echo (flow from Seuj09/edk2-sprd install_win11.cmd)
set WINDRV=
set ESPDRV=
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
  if exist %%d:\install.swm set WINDRV=%%d:
  if exist %%d:\EFI\Boot\bootaa64.efi set ESPDRV=%%d:
)
if not defined WINDRV (
  echo ERROR: install.swm not found on any volume. Copy install*.swm to the windows partition.
  goto fail
)
if not defined ESPDRV (
  echo ERROR: ESP with EFI\Boot\bootaa64.efi not found.
  goto fail
)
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
ren %WINDRV%\install_win10.cmd install_win10.done
echo.
echo ===== INSTALL COMPLETE, rebooting into Windows =====
set /a N=15*20000
for /l %%i in (1,1,%N%) do rem
wpeutil reboot
exit /b 0

:fail
echo.
echo Install did not finish. Screen stays here, take a photo.
set /a N=120*20000
for /l %%i in (1,1,%N%) do rem
exit /b 1
