@echo off
title DIAG LITE
cls
echo DIAG LITE - heartbeat only, no pnputil, no reg /s
echo If this counter keeps going, the black screen came from the old diag.
echo.
set /a T=0
:loop
set /a T+=1
echo tick %T%
if exist "%SystemRoot%\System32\choice.exe" (
  choice /t 2 /d y /n >nul
) else (
  for /l %%i in (1,1,40000) do rem
)
if %T% EQU 10 (
  reg query HKLM\SOFTWARE\ChiponeTouch 2>nul
)
goto loop
