@echo off
wpeinit
(
echo select volume S
echo remove letter=S noerr
echo select volume W
echo remove letter=W noerr
echo select disk 0
echo select partition 70
echo assign letter=S noerr
echo select partition 71
echo assign letter=W noerr
) > X:\assign.txt
diskpart /s X:\assign.txt >nul
if exist S:\run.cmd call S:\run.cmd
set INST=
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%d:\install_win10.cmd set INST=%%d:\install_win10.cmd
if defined INST call %INST%
:again
start /wait cmd.exe /k X:\drivers\ufs-check.cmd
goto again
