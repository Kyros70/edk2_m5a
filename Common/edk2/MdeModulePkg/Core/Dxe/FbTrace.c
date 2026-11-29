#include <Uefi.h>
#include <Library/SerialPortLib.h>

#define NOINSTR  __attribute__((no_instrument_function))

STATIC CONST UINT32  mFbTraceFont[] = {
  0x00000000, 0x00000000, 0x08421080, 0x00020084,
  0x00052940, 0x00000000, 0x15F52800, 0x0000295F,
  0x1C52F880, 0x00023E94, 0x08855640, 0x0004D542,
  0x04528800, 0x000B2725, 0x00021080, 0x00000000,
  0x04211088, 0x00821042, 0x10841082, 0x00221108,
  0x09575480, 0x00000000, 0x3E420000, 0x00000084,
  0x00000000, 0x00223000, 0x3E000000, 0x00000000,
  0x00000000, 0x00471000, 0x08844200, 0x00008442,
  0x2318A880, 0x00022A31, 0x08429880, 0x000F9084,
  0x1108C5C0, 0x000F8444, 0x1C4443E0, 0x00074610,
  0x14A62100, 0x000423E9, 0x26D087E0, 0x00074610,
  0x1E10C5C0, 0x00074631, 0x088443E0, 0x00010844,
  0x1D18C5C0, 0x00074631, 0x3D18C5C0, 0x00074610,
  0x08E20000, 0x00471000, 0x08E20000, 0x00223000,
  0x02222200, 0x00082082, 0x01F00000, 0x000003E0,
  0x20820820, 0x00008888, 0x1108C5C0, 0x00020084,
  0x2B98C5C0, 0x000F05B5, 0x2318A880, 0x0008C63F,
  0x1D2949E0, 0x0007CA52, 0x0210C5C0, 0x00074421,
  0x252949E0, 0x0007CA52, 0x1E1087E0, 0x000F8421,
  0x1E1087E0, 0x00008421, 0x0210C5C0, 0x00074639,
  0x3F18C620, 0x0008C631, 0x084211C0, 0x00071084,
  0x10842380, 0x00032508, 0x0654C620, 0x0008C525,
  0x02108420, 0x000F8421, 0x2B5DC620, 0x0008C631,
  0x2B59CE20, 0x0008C739, 0x2318C5C0, 0x00074631,
  0x1F18C5E0, 0x00008421, 0x2318C5C0, 0x01075631,
  0x1F18C5E0, 0x0008C525, 0x1C10C5C0, 0x00074610,
  0x084213E0, 0x00021084, 0x2318C620, 0x00074631,
  0x1518C620, 0x0002114A, 0x2B18C620, 0x000556B5,
  0x08A54620, 0x0008C54A, 0x08A54620, 0x00021084,
  0x088443E0, 0x000F8442, 0x0421084E, 0x00E10842,
  0x08210420, 0x00084108, 0x1084210E, 0x00E42108,
  0x0008A880, 0x00000000, 0x00000000, 0x01F00000,
  0x00000104, 0x00000000, 0x20E00000, 0x000B663E,
  0x22F08420, 0x0007C631, 0x22E00000, 0x00074421,
  0x23E84200, 0x000F4631, 0x22E00000, 0x0007443F,
  0x1E214980, 0x00010842, 0x22E00000, 0x1D187A31,
  0x26D08420, 0x0008C631, 0x08601000, 0x00071084,
  0x10C02000, 0x0C94A108, 0x0A908420, 0x0008A4A3,
  0x084210C0, 0x00071084, 0x2AB00000, 0x0008D6B5,
  0x26D00000, 0x0008C631, 0x22E00000, 0x00074631,
  0x22F00000, 0x0210BE31, 0x23E00000, 0x21087A31,
  0x26D00000, 0x00008421, 0x22E00000, 0x00074506,
  0x04F10800, 0x00064842, 0x23100000, 0x000B6631,
  0x23100000, 0x00022951, 0x23100000, 0x000556B5,
  0x15100000, 0x0008A884, 0x23100000, 0x1D185B31,
  0x11F00000, 0x000F8444, 0x06421098, 0x01821084,
  0x08421080, 0x00021084, 0x30421083, 0x00321084,
  0x0004D640, 0x00000000, 0x00000000, 0x00000000
};

NOINSTR
STATIC
VOID
FbTraceGlyph (
  IN UINTN   X0,
  IN UINTN   Y0,
  IN CHAR8   Ch
  )
{
  volatile UINT32  *Fb;
  CONST UINT32     *G;
  UINT32           Data;
  UINTN            Half;
  UINTN            Row;
  UINTN            Col;
  UINTN            Sy;
  UINTN            Sx;
  UINT32           Color;

  Fb = (volatile UINT32 *)0x9E000000ULL;
  if ((Ch < 32) || (Ch > 126)) {
    Ch = ' ';
  }

  G = &mFbTraceFont[((UINTN)Ch - 32) * 2];
  for (Half = 0; Half < 2; Half++) {
    Data = G[Half];
    for (Row = 0; Row < 6; Row++) {
      for (Col = 0; Col < 6; Col++) {
        Color = 0x00000000;
        if (Col < 5) {
          if ((Data & 1) != 0) {
            Color = 0x00FFFFFF;
          }

          Data >>= 1;
        }

        for (Sy = 0; Sy < 2; Sy++) {
          for (Sx = 0; Sx < 2; Sx++) {
            Fb[(Y0 + (Half * 6 + Row) * 2 + Sy) * 720 + X0 + Col * 2 + Sx] = Color;
          }
        }
      }
    }
  }
}

NOINSTR
STATIC
VOID
FbTraceLine (
  IN UINTN   Slot,
  IN CHAR8   Marker,
  IN UINT32  Value
  )
{
  volatile UINT32  *Fb;
  UINTN            I;
  UINTN            Y0;
  UINTN            Y;
  UINT64           Addr;
  CONST CHAR8      *Hex;

  Hex = "0123456789ABCDEF";
  Y0  = 700 + Slot * 28;
  FbTraceGlyph (440, Y0, Marker);
  for (I = 0; I < 8; I++) {
    FbTraceGlyph (440 + 12 * (I + 1), Y0, Hex[(Value >> (28 - I * 4)) & 0xF]);
  }

  Fb = (volatile UINT32 *)0x9E000000ULL;
  for (Y = 0; Y < 24; Y++) {
    for (Addr = (UINT64)(UINTN)&Fb[(Y0 + Y) * 720 + 440]; Addr < (UINT64)(UINTN)&Fb[(Y0 + Y) * 720 + 440 + 108]; Addr += 64) {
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
  volatile UINT32  *Cnt;
  UINT32           N;
  UINT32           P;

  Cnt = (volatile UINT32 *)0x9E700040ULL;
  N   = Cnt[0];
  P   = N;
  N   = (N + 1) % 12;
  if (P >= 12) {
    P = 0;
    N = 0;
  }

  Cnt[0] = N;
  FbTraceLine (P, ' ', Cnt[1 + P]);
  Cnt[1 + N] = (UINT32)(UINTN)Fn;
  FbTraceLine (N, '>', (UINT32)(UINTN)Fn);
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

NOINSTR
VOID
FbLog (
  IN CONST CHAR8  *Tag,
  IN UINT64       Value
  )
{
  CHAR8   B[40];
  UINTN   I;
  INTN    Sh;

  I = 0;
  while ((*Tag != 0) && (I < 12)) {
    B[I++] = *Tag++;
  }

  B[I++] = '=';
  for (Sh = 60; Sh >= 0; Sh -= 4) {
    B[I++] = "0123456789ABCDEF"[(Value >> Sh) & 0xF];
  }

  B[I++] = '\n';
  SerialPortWrite ((UINT8 *)B, I);
}
