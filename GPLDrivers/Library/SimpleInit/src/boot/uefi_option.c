/*
 *
 * Copyright (C) 2021 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 */

#include<Library/UefiBootManagerLib.h>
#include<Library/UefiRuntimeServicesTableLib.h>
#include<Guid/GlobalVariable.h>
#include"logger.h"
#include"boot.h"
#include"confd.h"
#define TAG "option"

int run_boot_uefi_option(boot_config*boot){
	UINTN cnt=0,i=0,opt;
	EFI_BOOT_MANAGER_LOAD_OPTION*bo;
	if(confd_get_type_base(boot->key,"option")!=TYPE_INTEGER)ERET(EINVAL);
	if(!(bo=EfiBootManagerGetLoadOptions(&cnt,LoadOptionTypeBoot))||cnt<=0)
		return ENUM(trlog_warn(ENOENT,"no any option found"));
	opt=(UINTN)confd_get_integer_base(boot->key,"option",0x10000);
	if(opt>0xFFFF)ERET(EINVAL);
	for(i=0;i<cnt;i++){
		if(bo[i].OptionNumber!=opt)continue;
		{
			/* boot on a clean state: BootNext + skip-Simple-Init flag, then cold reset */
			EFI_GUID skip={0x5b3e6f21,0x7a4c,0x4d2e,{0x9a,0x1b,0x3c,0x58,0x6e,0x02,0xd7,0xf4}};
			UINT16 next=(UINT16)opt;
			UINT8 one=1;
			UINT32 at=EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
			if(!EFI_ERROR(gRT->SetVariable(L"BootNext",&gEfiGlobalVariableGuid,at,sizeof(next),&next))&&
				!EFI_ERROR(gRT->SetVariable(L"SimpleInitSkip",&skip,at,sizeof(one),&one))){
				tlog_notice("rebooting to start option %04x on a clean state",(unsigned)opt);
				gRT->ResetSystem(EfiResetCold,EFI_SUCCESS,0,NULL);
			}
		}
		EfiBootManagerBoot(&bo[i]);
		return 0;
	}
	return ENUM(trlog_warn(ENOENT,"no match option (%04llu) found",(unsigned long long)opt));
}
