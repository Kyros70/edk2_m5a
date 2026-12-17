/* sprdwcn.h - shared declarations for the UMS9230 WCN (SC2355) driver */
#ifndef SPRDWCN_H
#define SPRDWCN_H

#include <ntddk.h>

#define LOG_KEY        L"\\Registry\\Machine\\SOFTWARE\\SprdWcn"
#define TAG            'nCWS'

#define WCN_MEM_BASE        0x87000000ULL
#define WCN_MEM_SIZE        0x00800000UL
#define WCN_FW_MAX          0x00240000UL
#define WCN_SMEM_BASE       0x87240000ULL
#define WCN_SMEM_SIZE       0x00240000UL
#define WCN_WIFI_DMA_BASE   0x87500000ULL
#define WCN_WIFI_DMA_SIZE   0x00100000UL
#define WCN_SYNC_BASE       0x877fdc00ULL
#define WCN_SYNC_SIZE       0x2000UL
#define WCN_BOOT_MAGIC      0xf0f0f0ffUL

#define PA_MBOX_IN          0x641c0000ULL
#define PA_MBOX_OUT         0x641d0000ULL

typedef struct _SBLOCK {
    UCHAR   Id;
    BOOLEAN RemoteOpen;
    BOOLEAN Inited;
    ULONG   TxCount, TxSize, RxCount, RxSize;
    ULONG   SmemOff;      /* offset of the channel memory inside the 8 MB WCN mapping */
    ULONG   SmemPhys;
    ULONG   TxPoolOff, RxPoolOff, TxRingOff, RxRingOff;   /* offsets inside the channel memory */
    ULONG   RxMsgs, TxMsgs;
} SBLOCK, *PSBLOCK;

#define BSS_MAX 32
typedef struct _BSS {
    UCHAR Bssid[6];
    UCHAR Channel;
    CHAR  Signal;
    UCHAR SsidLen;
    UCHAR Ssid[32];
    UCHAR Flags;          /* 1 = RSN (WPA2), 2 = WPA1, 4 = privacy bit */
} BSS, *PBSS;

typedef struct _LINK {
    SBLOCK  Ch[3];        /* 0 = cmd (ch 7), 1 = data0 (ch 8), 2 = data1 (ch 9) */
    ULONG   OutDepth;
    BOOLEAN InCmd;
    BOOLEAN RspReady;
    BOOLEAN ScanDone;
    BOOLEAN PwrAckPending;
    ULONG   CmdTimestamp;
    UCHAR   CmdId;
    ULONG   RspLen;
    UCHAR   Rsp[2048];
    UCHAR   Tx[2048];
    UCHAR   RxB[2048];
    ULONG   NextSmem;     /* bump allocator for channel memory (offset inside WCN mapping) */
    ULONG   SmsgCount;
    ULONG   SmsgLog[16][2];
    ULONG   NBss;
    BSS     Bss[BSS_MAX];
    ULONG   ConnState;    /* 0 idle, 1 connecting, 2 connected */
    UCHAR   MacAddr[6];
} LINK, *PLINK;

typedef struct _WCN_EXT {
    PDEVICE_OBJECT Next;
    PKTHREAD       Thread;
    volatile LONG  Stopping;
    PUCHAR         Adi, Gpio, Pmu, AonApb, PubApb, WcnAonApb, WcnAonAhb, WcnBtwfAhb;
    PUCHAR         Mem, FwMem, Smem, Sync, MboxIn, MboxOut;
    PLINK          Link;
} WCN_EXT, *PWCN_EXT;

/* sprdwcn.c */
VOID    WcnLog(PCSTR Fmt, ...);
VOID    LogVal(PCWSTR Name, ULONG V);
VOID    LogBin(PCWSTR Name, PVOID P, ULONG Len);
VOID    SetVal(PCWSTR Name, ULONG Type, PVOID Data, ULONG Len);
BOOLEAN ReadDword(PCWSTR Name, PULONG Out);
ULONG   Rd(PUCHAR Base, ULONG Off);
VOID    Wr(PUCHAR Base, ULONG Off, ULONG V);
VOID    SleepMs(ULONG Ms);
BOOLEAN FileExists(PCWSTR Path);

/* sprdwcn_link.c */
NTSTATUS WcnLinkRun(PWCN_EXT E);

#endif
