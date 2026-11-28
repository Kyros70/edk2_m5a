#include <Uefi.h>

#define NOINSTR  __attribute__((no_instrument_function))

NOINSTR
STATIC
VOID
FbTraceDraw (
  IN UINTN   Y0,
  IN UINT32  Value
  )
{
  volatile UINT32  *Fb;
  UINTN            B;
  UINTN            X;
  UINTN            Y;
  UINTN            X0;
  UINT32           Color;
  UINT64           Addr;

  Fb = (volatile UINT32 *)0x9E000000ULL;
  for (B = 0; B < 32; B++) {
    Color = ((Value >> (31 - B)) & 1) ? 0x00FFFFFF : 0x00303030;
    X0    = 16 + B * 8 + (B / 8) * 10;
    for (Y = 0; Y < 6; Y++) {
      for (X = 0; X < 6; X++) {
        Fb[(Y0 + Y) * 720 + X0 + X] = Color;
      }
    }
  }

  for (Y = 0; Y < 6; Y++) {
    for (Addr = (UINT64)(UINTN)&Fb[(Y0 + Y) * 720 + 16]; Addr < (UINT64)(UINTN)&Fb[(Y0 + Y) * 720 + 16 + 300]; Addr += 64) {
      __asm__ volatile ("dc civac, %0" : : "r" (Addr) : "memory");
    }
  }
}

NOINSTR
VOID
__cyg_profile_func_enter (
  VOID  *Fn,
  VOID  *Site
  )
{
  FbTraceDraw (1300, (UINT32)(UINTN)Fn);
  FbTraceDraw (1330, (UINT32)(UINTN)Site);
  __asm__ volatile ("dsb sy" : : : "memory");
}

NOINSTR
VOID
__cyg_profile_func_exit (
  VOID  *Fn,
  VOID  *Site
  )
{
}
