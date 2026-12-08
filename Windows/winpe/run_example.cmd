@echo off
set SRC=
for %%d in (C D E F G H I J K L M N O P Q R T U V W Y Z) do if exist %%d:\install.swm set SRC=%%d:
if not defined SRC goto :eof
dism /Apply-Image /ImageFile:%SRC%\install.swm /SWMFile:%SRC%\install*.swm /Index:1 /ApplyDir:%SRC%\
bcdboot %SRC%\Windows /s S: /f UEFI
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} testsigning on
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} nointegritychecks on
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} numproc 1
wpeutil reboot
