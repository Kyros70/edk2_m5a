all:
	x86_64-w64-mingw32-gcc -shared -o SprdUfs.sys SprdUfs.c Device.c -nostdlib -nodefaultlibs -Wl,-subsystem,native -Wl,-entry,DriverEntry -I.
