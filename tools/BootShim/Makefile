ARCH              = arm64
TOOLCHAIN         ?= $(if $(wildcard /usr/bin/clang),/usr/bin,/c/Users/RDP/Downloads/lEg7-/toolchain/bin)
CC                 = $(TOOLCHAIN)/clang
OBJCOPY            = $(TOOLCHAIN)/llvm-objcopy
CLANG_TARGET       = -target aarch64-linux-gnu

all: BootShim.elf BootShim.bin BootShim.Dualboot.elf BootShim.Dualboot.bin

BootShim.bin: BootShim.elf
	$(OBJCOPY) -O binary $< $@

BootShim.elf: BootShim.S
	$(CC) $(CLANG_TARGET) -c $< -o $@ -DUEFI_BASE=$(UEFI_BASE) -DUEFI_SIZE=$(UEFI_SIZE)

BootShim.Dualboot.bin: BootShim.Dualboot.elf
	$(OBJCOPY) -O binary $< $@

BootShim.Dualboot.elf: BootShim.Dualboot.S
	$(CC) $(CLANG_TARGET) -c $< -o $@ -DUEFI_BASE=$(UEFI_BASE) -DUEFI_SIZE=$(UEFI_SIZE)

BootShim.S:

BootShim.Dualboot.S:
