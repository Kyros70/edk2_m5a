@echo off
title UFS CHECK
cls
echo ===== UFS CHECK =====
echo [1] driver file in image:
dir /b X:\Windows\System32\drivers\SprdUfs.sys 2>nul
if errorlevel 1 echo   MISSING
echo [2] ACPI SPRD8000 device:
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\SPRD8000\0 /v Service 2>nul
if errorlevel 1 echo   NO DEVICE (UEFI has no UFS0 entry)
echo [3] driver diag:
reg query HKLM\SYSTEM\CurrentControlSet\Services\SprdUfs\Diag 2>nul
if errorlevel 1 echo   NO DIAG KEY (driver never ran)
echo [4] disks:
diskpart /s X:\drivers\dp.txt
echo ===== take a photo =====
:w
if exist "%SystemRoot%\System32\choice.exe" (
  choice /t 600 /d y /n >nul
) else (
  for /l %%i in (1,1,400000) do rem
)
goto w
