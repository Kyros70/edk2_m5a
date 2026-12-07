@echo off
:again
start /wait cmd.exe /k X:\drivers\ufs-check.cmd
goto again
