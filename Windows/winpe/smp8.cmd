@echo off
rem Creates two one-shot SMP boot entries (8 cores, 6 cores) next to the safe 1-core default.
rem The next boot uses the 8-core entry once; if it crashes, the following boot is the 1-core default again.
bcdedit /set {bootmgr} timeout 5
for /f "tokens=2 delims={}" %%i in ('bcdedit /copy {current} /d "Windows 10 - 8 cores"') do set "G8={%%i}"
bcdedit /set %G8% numproc 8
for /f "tokens=2 delims={}" %%i in ('bcdedit /copy {current} /d "Windows 10 - 6 cores A55"') do set "G6={%%i}"
bcdedit /set %G6% numproc 6
bcdedit /bootsequence %G8%
bcdedit /enum
echo.
echo Next boot: 8 cores. Restart with: shutdown /r /t 0
