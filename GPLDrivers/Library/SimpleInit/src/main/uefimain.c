/*
 *
 * Copyright (C) 2021 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 */

#ifdef ENABLE_UEFI
#include<Library/PcdLib.h>
#include<Library/UefiLib.h>
#include<Library/BaseLib.h>
#include<Library/PrintLib.h>
#include<Library/BaseMemoryLib.h>
#include<Library/UefiRuntimeServicesTableLib.h>
#include<Library/UefiBootServicesTableLib.h>
#include<Library/DebugLib.h>
#include<Library/UefiBootManagerLib.h>
#include<Library/ReportStatusCodeLib.h>
#ifdef ENABLE_LUA
#include"xlua.h"
#endif
#include"boot.h"
#include"confd.h"
#include"errno.h"
#include"logger.h"
#include"setjmp.h"
#include"language.h"
#include"gui.h"
#include"gui/splash.h"
#define TAG "main"

EFI_STATUS EFIAPI UefiMain(IN EFI_HANDLE ih,IN EFI_SYSTEM_TABLE*st);
static CHAR8 si_buf[4096];
static UINTN si_len=0;
void si_log(const char*fmt,...){
	VA_LIST a;
	CHAR8 line[160];
	VA_START(a,fmt);
	AsciiVSPrint(line,sizeof(line),fmt,a);
	VA_END(a);
	UINTN l=AsciiStrLen(line);
	if(si_len+l+1<sizeof(si_buf)){CopyMem(si_buf+si_len,line,l);si_len+=l;si_buf[si_len]=0;}
	EFI_GUID g={0x5a1c0de1,0x0b0b,0x4c4c,{0x9d,0x11,0x22,0x33,0x44,0x55,0x66,0x77}};
	gRT->SetVariable(L"SimpleInitLog",&g,EFI_VARIABLE_BOOTSERVICE_ACCESS,si_len+1,si_buf);
}
void si_exit_trace(int status,void*ra){
	si_log("[SI] exit(%d) ra=%p base=%p\n",status,ra,&UefiMain);
}

int main_retval=0;
jmp_buf main_exit;
extern int bootmenu_draw();

static void show_bootmenu(void*d __attribute__((unused))){
	bootmenu_draw();
}

extern void boot_resume_efi(void);
static int post_main(){
	int r;
	logger_set_console(PcdGetBool(PcdLoggerdUseConsole));
	si_log("[SI] >confd_init\n");confd_init();
	si_log("[SI] >logger_init\n");logger_init();
	si_log("[SI] logger_init done\n");
	boot_resume_efi();
	si_log("[SI] tlog_notice\n");
	tlog_notice("initialize simple-init");
	si_log("[SI] >gui_pre_init\n");
	tlog_debug("simple init main entry point at %p",&UefiMain);
	if((r=gui_pre_init())!=0){si_log("[SI] gui_pre_init=%d\n",r);return r;}
	if((r=gui_screen_init())!=0){si_log("[SI] gui_screen_init=%d\n",r);return r;}
	si_log("[SI] >splash_draw\n");gui_splash_draw();
	lv_task_handler();

	gui_splash_set_text(true,_("Initializing config store..."));
	confd_dump(LEVEL_VERBOSE);

	gui_splash_set_text(true,_("Loading extra UEFI Drivers..."));
	si_log("[SI] >load_drivers\n");boot_load_drivers();

	gui_splash_set_text(true,_("Initializing I18N locale..."));
	char*lang=confd_get_string("language",NULL);
	if(lang)lang_set(lang);
	lang_init_locale();

	gui_splash_set_text(true,_("Initializing Boot Manager..."));
	si_log("[SI] >boot_init_configs\n");boot_init_configs();

	#ifdef ENABLE_LUA
	gui_splash_set_text(true,_("Initializing LUA Framework..."));
	lua_State*L=xlua_init();
	if(L){
		xlua_run_confd(L,TAG,"lua.on_post_startup");
		lua_close(L);
	}
	#endif

	gui_splash_set_text(true,_("Starting boot menu..."));
	si_log("[SI] >splash_exit\n");gui_splash_exit(true,show_bootmenu);
	r=gui_main();
	si_log("[SI] gui_main returned %d\n",r);
	if(r!=0)return r;
	return 0;
}

// simple-init uefi entry point
EFI_STATUS EFIAPI UefiMain(IN EFI_HANDLE ih,IN EFI_SYSTEM_TABLE*st){
	gBS->SetWatchdogTimer(0,0,0,NULL);/* BDS arms a 5 min watchdog for boot options: disable it */
	REPORT_STATUS_CODE(EFI_PROGRESS_CODE,(EFI_SOFTWARE_DXE_BS_DRIVER|EFI_SW_PC_USER_SETUP));

	EfiBootManagerConnectAll();
	EfiBootManagerRefreshAllBootOption();
	DEBUG((EFI_D_INFO,"Initialize SimpleInit GUI...\n"));

	errno=0;
	main_retval=0;
	if(setjmp(main_exit)==0)
		main_retval=post_main();
	si_log("[SI] UefiMain returning %d\n",main_retval);
	return main_retval==0?EFI_SUCCESS:EFI_ABORTED;
}
#endif
