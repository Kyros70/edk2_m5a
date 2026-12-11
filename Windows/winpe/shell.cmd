@echo off
wpeinit
echo list volume > X:\lv.txt
diskpart /s X:\lv.txt > X:\lv.out
set ESPVOL=
set WINVOL=
for /f "tokens=2" %%v in ('find /i "WINESP" X:\lv.out') do set ESPVOL=%%v
for /f "tokens=2" %%v in ('find /i "WINDOWS" X:\lv.out') do set WINVOL=%%v
for /f "tokens=2" %%v in ('find /i "WINOS" X:\lv.out') do set WINVOL=%%v
(
echo select volume S
echo remove letter=S noerr
echo select volume W
echo remove letter=W noerr
if defined ESPVOL (
echo select volume %ESPVOL%
echo assign letter=S noerr
) else (
echo select disk 0
echo select partition 70
echo assign letter=S noerr
)
if defined WINVOL (
echo select volume %WINVOL%
echo assign letter=W noerr
) else (
echo select disk 0
echo select partition 71
echo assign letter=W noerr
)
) > X:\assign.txt
diskpart /s X:\assign.txt > X:\assign.out
if exist S:\run.cmd call S:\run.cmd
set INST=
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%d:\install_win10.cmd set INST=%%d:\install_win10.cmd
if defined INST call %INST%
:again
start /wait cmd.exe /k X:\drivers\ufs-check.cmd
goto again
