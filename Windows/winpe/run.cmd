@echo off
echo run.cmd start > S:\run.log
set WV=
for /f "tokens=2" %%v in ('find /i "WINOS" X:\lv.out') do set WV=%%v
echo winos volume=%WV% >> S:\run.log
if not defined WV goto done
(
echo select volume %WV%
echo attributes volume clear hidden noerr
echo attributes volume clear readonly noerr
echo assign letter=W noerr
) > X:\assignw.txt
diskpart /s X:\assignw.txt > S:\assignw.out 2>&1
if exist W:\install_win10.cmd (
  echo launching install >> S:\run.log
  start "M5A install" /wait cmd.exe /c W:\install_win10.cmd
  echo install window closed >> S:\run.log
) else (
  echo no W:\install_win10.cmd >> S:\run.log
)
:done
echo run.cmd end >> S:\run.log
