/*
 *
 * Copyright (C) 2021 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 */

#if defined (__aarch64__) || defined(__arm__)
#include<Library/BaseMemoryLib.h>
#include<Protocol/GraphicsOutput.h>
#include<Uefi.h>
#include<Library/ArmLib.h>
#include<Library/UefiLib.h>
#include<Library/DebugLib.h>
#include<Library/ReportStatusCodeLib.h>
#include<Library/MemoryAllocationLib.h>
#include<Library/UefiBootServicesTableLib.h>
#include<Library/CacheMaintenanceLib.h>
#include"str.h"
#include"confd.h"
#include"logger.h"
#include"internal.h"
#define TAG "linux-arm"

typedef VOID (*ARM_V7_CACHE_OPERATION)(UINTN);
typedef VOID (*AARCH64_CACHE_OPERATION)(UINTN);
extern VOID ArmV7DataCacheOperation(IN ARM_V7_CACHE_OPERATION DataCacheOperation);
extern VOID AArch64DataCacheOperation(IN AARCH64_CACHE_OPERATION DataCacheOperation);
extern VOID EFIAPI ArmInvalidateDataCacheEntryBySetWay(IN UINTN SetWayFormat);
extern VOID EFIAPI ArmCleanDataCacheEntryBySetWay(IN UINTN SetWayFormat);
#if defined(__arm__)
#define DataCacheOperation ArmV7DataCacheOperation
#elif defined(__aarch64__)
#define DataCacheOperation AArch64DataCacheOperation
#endif

static VOID EFIAPI ArmInvalidateDataCacheInternal(VOID){
	// FUCK ASSERT
	ArmDataSynchronizationBarrier();
	DataCacheOperation(ArmInvalidateDataCacheEntryBySetWay);
}

static VOID EFIAPI ArmCleanDataCacheInternal(VOID){
	// FUCK ASSERT
	ArmDataSynchronizationBarrier();
	DataCacheOperation(ArmCleanDataCacheEntryBySetWay);
}

static volatile UINT32*boot_fb=NULL;
static UINTN boot_fb_stride=0,boot_fb_w=0;

static void boot_fb_init(void){
	EFI_GRAPHICS_OUTPUT_PROTOCOL*gop=NULL;
	if(EFI_ERROR(gBS->LocateProtocol(&gEfiGraphicsOutputProtocolGuid,NULL,(VOID**)&gop))||!gop||!gop->Mode||!gop->Mode->Info)return;
	boot_fb=(volatile UINT32*)(UINTN)gop->Mode->FrameBufferBase;
	boot_fb_stride=gop->Mode->Info->PixelsPerScanLine;
	boot_fb_w=gop->Mode->Info->HorizontalResolution;
}

//visible even after ExitBootServices/MMU off: coloured strip, one per stage
static void boot_mark(int slot,UINT32 color){
	UINTN x,y;
	if(!boot_fb)return;
	for(y=(UINTN)slot*12;y<(UINTN)slot*12+10;y++)
		for(x=0;x<boot_fb_w&&x<200;x++)
			boot_fb[y*boot_fb_stride+x]=color;
}

static void platform_cleanup(linux_boot*lb){
	DEBUG((EFI_D_INFO,"boot: cleanup platform...\n"));

	ArmCleanDataCacheInternal();
	ArmDisableDataCache();
	ArmInvalidateDataCacheInternal();

	ArmDisableInstructionCache();
	ArmInvalidateInstructionCache();

	ArmDisableMmu();
}

static void exit_boot_services(void){
	UINT32 dv;
	EFI_STATUS st;
	EFI_MEMORY_DESCRIPTOR *map=NULL;
	UINTN size=0,pages=0,mk,ds;

	DEBUG((EFI_D_INFO,"boot: shutdown uefi boot services...\n"));
	do{
		st=gBS->GetMemoryMap(&size,map,&mk,&ds,&dv);
		if(st==EFI_BUFFER_TOO_SMALL){
			pages=EFI_SIZE_TO_PAGES(size)+1;
			map=AllocatePages(pages);
			ASSERT((map!=NULL));
			if(!map)abort();
			st=gBS->GetMemoryMap(&size,map,&mk,&ds,&dv);
		}
		if(!EFI_ERROR(st)){
			st=gBS->ExitBootServices(gImageHandle,mk);
			if(EFI_ERROR(st)){
				FreePages(map,pages);
				map=NULL,size=0;
			}
		}
	}while(EFI_ERROR(st));
}

int boot_linux_arm(linux_boot*boot){
	linux_kernel_main main;

	switch(boot->arch){
		#ifdef __arm__
		case ARCH_ARM32:
			if(!is_kernel_arm32(&boot->kernel))goto inv_kernel;
		break;
		#endif
		#ifdef __aarch64__
		case ARCH_ARM64:
			if(!is_kernel_arm64(&boot->kernel))goto inv_kernel;
		break;
		#endif
		default:return -1;
	}

	if(!boot->dtb.address){
		tlog_error("missing dtb for linux arm boot");
		return -1;
	}

	if(boot->dtb.size>MAX_DTB_SIZE){
		char buf[64];
		tlog_error(
			"dtb too large: %zu bytes (%s)",boot->dtb.size,
			make_readable_str_buf(buf,sizeof(buf),boot->dtb.size,1,0)
		);
		return -1;
	}

	{
		UINTN ka=(UINTN)boot->kernel.address;
		UINTN kn=(ka&~((UINTN)MEM_ALIGN-1))+LINUX_ARM64_OFFSET;
		if(boot->arch==ARCH_ARM64&&kn<ka&&(ka&((UINTN)MEM_ALIGN-1))!=LINUX_ARM64_OFFSET){
			linux_trace("realign kernel %p -> %p",(void*)ka,(void*)kn);
			CopyMem((VOID*)kn,(VOID*)ka,boot->kernel.size);
			boot->kernel.address=(void*)kn;
		}
	}
	tlog_notice("kernel main at 0x%llx",(unsigned long long)(UINTN)boot->kernel.address);

	#ifdef __aarch64__
	switch(ArmReadCurrentEL()){
		case AARCH64_EL1:tlog_info("in arm64 EL1");break;
		case AARCH64_EL2:tlog_info("in arm64 EL2");break;
		case AARCH64_EL3:tlog_info("in arm64 EL3");break;
		default:tlog_warn("unknown EL");break;
	}
	#endif

	linux_trace("ready to boot event ...");
	EfiSignalEventReadyToBoot();
	REPORT_STATUS_CODE(
		EFI_PROGRESS_CODE,(
			EFI_SOFTWARE_DXE_BS_DRIVER|
			EFI_SW_DXE_BS_PC_READY_TO_BOOT_EVENT
		)
	);

	tlog_info("prepare platform for arm linux boot...");
	linux_trace("save config ...");
	confd_save_file(NULL);
	linux_trace("exit boot services ...");
	boot_fb_init();
	exit_boot_services();
	boot_mark(0,0x000000FF);/*blue: boot services exited*/
	platform_cleanup(boot);
	boot_mark(1,0x0000FF00);/*green: caches/MMU off, jumping*/

	// FIXME: cannot boot qualcomm android kernel now
	main.pointer=boot->kernel.address;
	DEBUG((EFI_D_INFO,"boot: run arm linux kernel main at 0x%llx\n",main.address));
	switch(boot->arch){
		case ARCH_ARM32:
			main.arm32(0,0,(UINTN)boot->dtb.address);
		break;
		case ARCH_ARM64:
			main.arm64((UINTN)boot->dtb.address,0,0,0);
		break;
		default:;
	}

	boot_mark(2,0x00FF0000);/*red: kernel returned*/
	DEBUG((EFI_D_ERROR,"Boot Failed\n"));
	ASSERT(FALSE);
	while(1)CpuDeadLoop();
	return 0;
	inv_kernel:
	tlog_error("kernel magic invalid");
	return -1;
}
#else
#include"internal.h"
int boot_linux_arm(linux_boot*boot __attribute__((unused))){return -1;}
#endif
