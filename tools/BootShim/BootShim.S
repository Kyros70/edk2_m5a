.text
.align 4
.global _Head
_Head:
	/* code0 + code1 form the ARM64 Image entry; keep them at 0x00-0x07. */
	adr		x1, _Payload
	b		_Start

	/* Fake Linux kernel header */

_StackBase:
	/* Text Offset */
	.quad UEFI_BASE

_StackSize:
	/* Image Size */
	.quad UEFI_SIZE + (_Payload - _Head)

	/* Flags */
	.quad 0

	/* Reserved */
	.quad 0

	/* Reserved */
	.quad 0

	/* Reserved */
	.quad 0

	/* ARM64 Magic */
	.ascii "ARM\x64"

	/* Reserved */
	.long 0

_Start:
	mov		x4, x1

	/* SEC calls ArmEnableVFP; grant EL1 FPEN before entering firmware. */
	mrs		x7, CPACR_EL1
	orr		x7, x7, #(3 << 20)
	msr		CPACR_EL1, x7
	isb

	ldr		x5, =UEFI_BASE
	cmp		x4, x5
	beq		_Entry
	ldr		x6, =UEFI_SIZE

_CopyLoop:
	ldp		x2, x3, [x4], #16
	stp		x2, x3, [x5], #16
	subs	x6, x6, #16
	b.ne		_CopyLoop

	/* Make the copied code visible to instruction fetch (Seuj09/edk2-sprd 82a86c5) */
	dsb		sy
	ic		iallu
	dsb		sy
	isb
	ldr		x5, =UEFI_BASE

_Entry:
	br		x5

_Dead:
	/* We should never get here */
	b		_Dead

	/* Flush literal pool before the appended firmware image. */
	.ltorg

.text
.align 4

_Payload:
	/* The firmware image is appended here by the packer. */
