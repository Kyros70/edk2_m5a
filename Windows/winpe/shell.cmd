@echo off
wpeinit
set INST=
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%d:\install_win10.cmd set INST=%%d:\install_win10.cmd
if defined INST call %INST%
:again
start /wait cmd.exe /k X:\drivers\ufs-check.cmd
goto again
