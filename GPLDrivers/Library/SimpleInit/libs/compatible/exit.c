#include "setjmp.h"
#include "stdlib.h"
#include <Library/UefiLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
extern int main_retval;
extern void si_exit_trace(int status,void*ra);
extern void si_log(const char*fmt,...);
extern jmp_buf main_exit;
weak_decl void exit(int status){
	si_exit_trace(status,__builtin_return_address(0));
	main_retval = status;          // Save our exit status.  Allows a status of 0.
	longjmp(main_exit, 0x55);     // Get out of here.  longjmp can't return 0. Use 0x55 for a non-zero value.
#ifdef __GNUC__
	__builtin_unreachable ();         // Keep GCC happy
#endif
}
weak_decl void abort(void){
	si_log("[SI] abort() ra=%p\n",__builtin_return_address(0));
	// FUCK YOU
	Print(L"FATAL ERROR\n");
	DEBUG((EFI_D_ERROR,"FATAL ERROR\n"));
	gBS->Stall(15000000);
	longjmp(main_exit, 0x56);
#ifdef __GNUC__
	__builtin_unreachable ();         // Keep GCC happy
#endif
}
