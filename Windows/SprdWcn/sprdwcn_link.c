/*
 * sprdwcn_link.c - SIPC transport (mailbox + smsg + sblock) and the SC23xx WiFi control plane,
 * ported from the mainline drivers/mailbox/sprd-mailbox.c, drivers/rpmsg/sprd_sipc_{core,sblock}.c
 * and drivers/net/wireless/unisoc/{cmd.c,protocol.h}.
 *
 * Everything is polled from one thread: no interrupts are used. The WCN memory is mapped
 * PAGE_NOCACHE (device memory on ARM64): only aligned 32-bit accesses, never Rtl*Memory on it.
 *
 * Stage 2 scope: bring up the sblock channels, read the firmware info, open the STA interface,
 * scan and log the results to HKLM\SOFTWARE\SprdWcn.
 */
#include "sprdwcn.h"

/* mailbox registers */
#define MB_ID           0x00
#define MB_MSG_LOW      0x04
#define MB_MSG_HIGH     0x08
#define MB_TRIGGER      0x0c
#define MB_FIFO_RST     0x10
#define MB_FIFO_STS     0x14
#define MB_IRQ_STS      0x18
#define MB_IRQ_MSK      0x1c
#define MB_FIFO_DEPTH   0x24
#define MB_IN_STS2      0x24
#define MB_SUPP_SPAN    0x6000
#define WCN_MBOX_ID     8

/* smsg */
#define SM_OPEN         1
#define SM_CLOSE        2
#define SM_DATA         3
#define SM_EVENT        4
#define SM_CMD          5
#define SM_DONE         6
#define SM_OPEN_MAGIC   0xBEEE
#define SB_CMD_INIT     1
#define SB_DONE_INIT    2
#define SB_EVT_SEND     1
#define SB_EVT_RELEASE  2

/* sblock header layout */
#define H_RING_TX       0
#define H_RING_RX       24
#define H_POOL_TX       48
#define H_POOL_RX       72
#define H_SIZE          96
#define F_ADDR          0
#define F_COUNT         4
#define F_SIZE          8
#define F_BLKS          12
#define F_RDPTR         16
#define F_WRPTR         20

/* wifi protocol */
#define HDR_CMD         0
#define HDR_EVENT       1
#define CMD_HDR_LEN     12
#define CMD_GET_INFO    0x01
#define CMD_SET_REGDOM  0x02
#define CMD_OPEN        0x03
#define CMD_POWER_SAVE  0x05
#define CMD_SCAN        0x0b
#define CMD_DOWNLOAD_INI 0x4c
#define EVT_CONNECT     0x80
#define EVT_DISCONNECT  0x81
#define EVT_SCAN_DONE   0x82
#define EVT_MGMT_FRAME  0x83
#define EVT_STA_LUT     0xf5
#define EVT_FW_PWR_DOWN 0xfa
#define MODE_STATION    1

#define CHID_CMD        7
#define CHID_DATA0      8
#define CHID_DATA1      9

#define CFG_PATH        L"\\SystemRoot\\System32\\drivers\\wifi_board_config.bin"

/* ------------------------------------------------------------------ memory helpers */

static ULONG MemRd(PWCN_EXT E, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(E->Mem + Off));
}

static VOID MemWr(PWCN_EXT E, ULONG Off, ULONG V)
{
    WRITE_REGISTER_ULONG((PULONG)(E->Mem + Off), V);
}

static VOID FromMem(PWCN_EXT E, ULONG Off, PVOID Dst, ULONG Len)
{
    ULONG I;
    PULONG D = (PULONG)Dst;
    for (I = 0; I < (Len + 3) / 4; I++) D[I] = MemRd(E, Off + I * 4);
}

static VOID ToMem(PWCN_EXT E, ULONG Off, PVOID Src, ULONG Len)
{
    ULONG I;
    PULONG S = (PULONG)Src;
    for (I = 0; I < (Len + 3) / 4; I++) MemWr(E, Off + I * 4, S[I]);
}

/* ------------------------------------------------------------------ mailbox */

static ULONG FifoLen(PWCN_EXT E, ULONG Sts)
{
    ULONG Wr_ = (Sts >> 16) & 0xFF;
    ULONG Rd_ = (Sts >> 24) & 0xFF;
    if (Wr_ == Rd_) return (Sts & (1UL << 2)) ? E->Link->OutDepth : 0;   /* outbox FIFO full */
    if (Wr_ > Rd_) return Wr_ - Rd_;
    return E->Link->OutDepth - Rd_ + Wr_;
}

static BOOLEAN SmsgSend(PWCN_EXT E, UCHAR Ch, UCHAR Type, USHORT Cmd, ULONG Value)
{
    ULONG Spin;
    ULONG Bit = 1UL << WCN_MBOX_ID;

    for (Spin = 0; Spin < 200000; Spin++) {
        if ((Rd(E->MboxIn, MB_IN_STS2) & Bit) == 0) break;
    }
    Wr(E->MboxIn, MB_MSG_LOW, (ULONG)Ch | ((ULONG)Type << 8) | ((ULONG)Cmd << 16));
    Wr(E->MboxIn, MB_MSG_HIGH, Value);
    Wr(E->MboxIn, MB_ID, WCN_MBOX_ID);
    KeMemoryBarrier();
    Wr(E->MboxIn, MB_TRIGGER, 1);
    for (Spin = 0; Spin < 200000; Spin++) {
        if ((Rd(E->MboxIn, MB_IN_STS2) & Bit) == 0) break;
    }
    Wr(E->MboxIn, MB_FIFO_RST, 0xFFFFFFFF);
    Wr(E->MboxIn, MB_IRQ_STS, 0xFFFFFFFF);
    return Spin < 200000;
}

static PSBLOCK ChanById(PWCN_EXT E, UCHAR Id)
{
    ULONG I;
    for (I = 0; I < 3; I++) if (E->Link->Ch[I].Id == Id) return &E->Link->Ch[I];
    return NULL;
}

/* ------------------------------------------------------------------ sblock */

static ULONG Fld(PSBLOCK B, ULONG Hdr, ULONG F)
{
    return B->SmemOff + Hdr + F;
}

static VOID SblockInit(PWCN_EXT E, PSBLOCK B, UCHAR Id, ULONG TxC, ULONG TxS, ULONG RxC, ULONG RxS)
{
    PLINK L = E->Link;
    ULONG I, Total, TxPool, RxPool, TxRing, RxRing, BlkAddr, Phys;

    Total = H_SIZE + (TxC + RxC) * 8 * 2 + TxS * TxC + RxS * RxC;
    B->Id = Id;
    B->TxCount = TxC; B->TxSize = TxS; B->RxCount = RxC; B->RxSize = RxS;
    B->SmemOff = L->NextSmem;
    B->SmemPhys = (ULONG)(WCN_MEM_BASE + B->SmemOff);
    L->NextSmem += (Total + 0xFFF) & ~0xFFFUL;
    Phys = B->SmemPhys;

    TxPool = H_SIZE;
    RxPool = TxPool + TxC * 8;
    TxRing = RxPool + RxC * 8;
    RxRing = TxRing + TxC * 8;
    B->TxPoolOff = TxPool; B->RxPoolOff = RxPool; B->TxRingOff = TxRing; B->RxRingOff = RxRing;
    BlkAddr = Phys + H_SIZE + 2 * (TxC + RxC) * 8;

    MemWr(E, Fld(B, H_POOL_TX, F_ADDR), BlkAddr);
    MemWr(E, Fld(B, H_POOL_TX, F_COUNT), TxC);
    MemWr(E, Fld(B, H_POOL_TX, F_SIZE), TxS);
    MemWr(E, Fld(B, H_POOL_TX, F_BLKS), Phys + TxPool);
    MemWr(E, Fld(B, H_POOL_TX, F_RDPTR), 0);
    MemWr(E, Fld(B, H_POOL_TX, F_WRPTR), TxC);
    for (I = 0; I < TxC; I++) {
        MemWr(E, B->SmemOff + TxPool + I * 8, BlkAddr);
        MemWr(E, B->SmemOff + TxPool + I * 8 + 4, TxS);
        BlkAddr += TxS;
    }

    MemWr(E, Fld(B, H_POOL_RX, F_ADDR), BlkAddr);
    MemWr(E, Fld(B, H_POOL_RX, F_COUNT), RxC);
    MemWr(E, Fld(B, H_POOL_RX, F_SIZE), RxS);
    MemWr(E, Fld(B, H_POOL_RX, F_BLKS), Phys + RxPool);
    MemWr(E, Fld(B, H_POOL_RX, F_RDPTR), 0);
    MemWr(E, Fld(B, H_POOL_RX, F_WRPTR), RxC);
    for (I = 0; I < RxC; I++) {
        MemWr(E, B->SmemOff + RxPool + I * 8, BlkAddr);
        MemWr(E, B->SmemOff + RxPool + I * 8 + 4, RxS);
        BlkAddr += RxS;
    }

    MemWr(E, Fld(B, H_RING_TX, F_ADDR), BlkAddr);
    MemWr(E, Fld(B, H_RING_TX, F_COUNT), TxC);
    MemWr(E, Fld(B, H_RING_TX, F_SIZE), TxS);
    MemWr(E, Fld(B, H_RING_TX, F_BLKS), Phys + TxRing);
    MemWr(E, Fld(B, H_RING_TX, F_RDPTR), 0);
    MemWr(E, Fld(B, H_RING_TX, F_WRPTR), 0);

    MemWr(E, Fld(B, H_RING_RX, F_ADDR), BlkAddr);
    MemWr(E, Fld(B, H_RING_RX, F_COUNT), RxC);
    MemWr(E, Fld(B, H_RING_RX, F_SIZE), RxS);
    MemWr(E, Fld(B, H_RING_RX, F_BLKS), Phys + RxRing);
    MemWr(E, Fld(B, H_RING_RX, F_RDPTR), 0);
    MemWr(E, Fld(B, H_RING_RX, F_WRPTR), 0);
    KeMemoryBarrier();
}

/* host -> firmware, one block. Returns FALSE when the channel is not ready or no block is free. */
static BOOLEAN SblockSend(PWCN_EXT E, PSBLOCK B, PVOID Data, ULONG Len)
{
    ULONG PoolRd, PoolWr, BlkAddr, RingWr, RingRd;

    if (!B->Inited || !B->RemoteOpen || Len > B->TxSize) return FALSE;
    PoolRd = MemRd(E, Fld(B, H_POOL_TX, F_RDPTR));
    PoolWr = MemRd(E, Fld(B, H_POOL_TX, F_WRPTR));
    if (PoolRd == PoolWr) return FALSE;
    BlkAddr = MemRd(E, B->SmemOff + B->TxPoolOff + (PoolRd % B->TxCount) * 8);
    MemWr(E, Fld(B, H_POOL_TX, F_RDPTR), PoolRd + 1);

    RingWr = MemRd(E, Fld(B, H_RING_TX, F_WRPTR));
    RingRd = MemRd(E, Fld(B, H_RING_TX, F_RDPTR));
    if ((RingWr - RingRd) >= B->TxCount) return FALSE;
    MemWr(E, B->SmemOff + B->TxRingOff + (RingWr % B->TxCount) * 8, BlkAddr);
    MemWr(E, B->SmemOff + B->TxRingOff + (RingWr % B->TxCount) * 8 + 4, Len);
    ToMem(E, BlkAddr - (ULONG)WCN_MEM_BASE, Data, Len);
    KeMemoryBarrier();
    MemWr(E, Fld(B, H_RING_TX, F_WRPTR), RingWr + 1);
    KeMemoryBarrier();
    B->TxMsgs++;
    SmsgSend(E, B->Id, SM_EVENT, SB_EVT_SEND, 0);
    return TRUE;
}

static VOID OnCmdChannelBlock(PWCN_EXT E, PUCHAR Buf, ULONG Len);

/* firmware -> host: drain the rx ring */
static VOID SblockDrain(PWCN_EXT E, PSBLOCK B)
{
    PLINK L = E->Link;
    ULONG RingRd, RingWr, BlkAddr, BlkLen, PoolWr, Copy;
    BOOLEAN Any = FALSE;

    for (;;) {
        RingRd = MemRd(E, Fld(B, H_RING_RX, F_RDPTR));
        RingWr = MemRd(E, Fld(B, H_RING_RX, F_WRPTR));
        if (RingRd == RingWr) break;
        BlkAddr = MemRd(E, B->SmemOff + B->RxRingOff + (RingRd % B->RxCount) * 8);
        BlkLen  = MemRd(E, B->SmemOff + B->RxRingOff + (RingRd % B->RxCount) * 8 + 4);
        Copy = BlkLen;
        if (Copy > sizeof(L->RxB)) Copy = sizeof(L->RxB);
        if (B->Id == CHID_CMD) {
            FromMem(E, BlkAddr - (ULONG)WCN_MEM_BASE, L->RxB, Copy);
            OnCmdChannelBlock(E, L->RxB, Copy);
        }
        B->RxMsgs++;
        MemWr(E, Fld(B, H_RING_RX, F_RDPTR), RingRd + 1);

        PoolWr = MemRd(E, Fld(B, H_POOL_RX, F_WRPTR));
        MemWr(E, B->SmemOff + B->RxPoolOff + (PoolWr % B->RxCount) * 8, BlkAddr);
        MemWr(E, B->SmemOff + B->RxPoolOff + (PoolWr % B->RxCount) * 8 + 4, B->RxSize);
        KeMemoryBarrier();
        MemWr(E, Fld(B, H_POOL_RX, F_WRPTR), PoolWr + 1);
        Any = TRUE;
    }
    if (Any) SmsgSend(E, B->Id, SM_EVENT, SB_EVT_RELEASE, 0);
}

/* ------------------------------------------------------------------ smsg dispatch + poll */

static VOID OnSmsg(PWCN_EXT E, ULONG Lo, ULONG Hi)
{
    PLINK L = E->Link;
    UCHAR Ch = (UCHAR)(Lo & 0xFF);
    UCHAR Type = (UCHAR)((Lo >> 8) & 0xFF);
    USHORT Cmd = (USHORT)(Lo >> 16);
    PSBLOCK B = ChanById(E, Ch);

    if (L->SmsgCount < 16) {
        L->SmsgLog[L->SmsgCount][0] = Lo;
        L->SmsgLog[L->SmsgCount][1] = Hi;
    }
    if (L->SmsgCount < 40) {
        WcnLog("SMSG ch=%u type=%u cmd=0x%04x val=0x%08x%s", Ch, Type, Cmd, Hi, B ? "" : " (unknown channel)");
    }
    L->SmsgCount++;
    if (B == NULL) return;

    switch (Type) {
    case SM_OPEN:
        B->RemoteOpen = TRUE;
        SmsgSend(E, Ch, SM_OPEN, SM_OPEN_MAGIC, 0);
        break;
    case SM_CLOSE:
        B->RemoteOpen = FALSE;
        B->Inited = FALSE;
        break;
    case SM_CMD:
        if (Cmd == SB_CMD_INIT) {
            SmsgSend(E, Ch, SM_DONE, SB_DONE_INIT, B->SmemPhys);
            B->Inited = TRUE;
        }
        break;
    case SM_EVENT:
        if (Cmd == SB_EVT_SEND) SblockDrain(E, B);
        break;
    default:
        break;
    }
}

static VOID PollBox(PWCN_EXT E, PUCHAR Box)
{
    ULONG Sts, N, I, Lo, Hi;

    Sts = Rd(Box, MB_FIFO_STS);
    N = FifoLen(E, Sts);
    if (N == 0) return;
    for (I = 0; I < N; I++) {
        Lo = Rd(Box, MB_MSG_LOW);
        Hi = Rd(Box, MB_MSG_HIGH);
        (VOID)Rd(Box, MB_ID);
        Wr(Box, MB_TRIGGER, 1);
        OnSmsg(E, Lo, Hi);
    }
    Wr(Box, MB_IRQ_STS, 0xFFFFFFFF);
}

static VOID Poll(PWCN_EXT E)
{
    PollBox(E, E->MboxOut);
    PollBox(E, E->MboxOut + MB_SUPP_SPAN);
    /* a rx ring can have data even when a SEND event was missed */
    SblockDrain(E, &E->Link->Ch[0]);
}

/* ------------------------------------------------------------------ BSS list */

static VOID ParseBeacon(PWCN_EXT E, PUCHAR P, ULONG Len, UCHAR Chan, CHAR Sig, PUCHAR Bssid)
{
    PLINK L = E->Link;
    PBSS B = NULL;
    ULONG I, Pos;
    UCHAR Flags = 0;
    UCHAR SsidLen = 0;
    UCHAR Ssid[32];

    if (Len < 36) return;
    if (P[34] & 0x10) Flags |= 4;
    RtlZeroMemory(Ssid, sizeof(Ssid));
    for (Pos = 36; Pos + 2 <= Len;) {
        UCHAR Id = P[Pos], L2 = P[Pos + 1];
        if (Pos + 2 + L2 > Len) break;
        if (Id == 0 && L2 <= 32) { SsidLen = L2; RtlCopyMemory(Ssid, P + Pos + 2, L2); }
        else if (Id == 48) Flags |= 1;
        else if (Id == 221 && L2 >= 4 && P[Pos + 2] == 0x00 && P[Pos + 3] == 0x50 && P[Pos + 4] == 0xF2 && P[Pos + 5] == 1) Flags |= 2;
        Pos += 2 + L2;
    }
    for (I = 0; I < L->NBss; I++) {
        if (RtlCompareMemory(L->Bss[I].Bssid, Bssid, 6) == 6) { B = &L->Bss[I]; break; }
    }
    if (B == NULL) {
        if (L->NBss >= BSS_MAX) return;
        B = &L->Bss[L->NBss++];
    }
    RtlCopyMemory(B->Bssid, Bssid, 6);
    B->Channel = Chan;
    B->Signal = Sig;
    B->SsidLen = SsidLen;
    RtlCopyMemory(B->Ssid, Ssid, 32);
    B->Flags = Flags;
}

/* ------------------------------------------------------------------ cmd channel rx */

static VOID OnCmdChannelBlock(PWCN_EXT E, PUCHAR Buf, ULONG Len)
{
    PLINK L = E->Link;
    UCHAR Type, Cmd;
    ULONG HLen, Ts;

    if (Len < CMD_HDR_LEN) return;
    Type = Buf[0] & 7;
    Cmd = Buf[1];
    HLen = (ULONG)Buf[2] | ((ULONG)Buf[3] << 8);
    Ts = (ULONG)Buf[4] | ((ULONG)Buf[5] << 8) | ((ULONG)Buf[6] << 16) | ((ULONG)Buf[7] << 24);
    if (HLen > Len || HLen < CMD_HDR_LEN) return;

    if (Type == HDR_CMD) {
        if (L->InCmd && Cmd == L->CmdId && Ts == L->CmdTimestamp) {
            L->RspLen = HLen;
            RtlCopyMemory(L->Rsp, Buf, HLen);
            L->RspReady = TRUE;
        }
        return;
    }
    if (Type != HDR_EVENT) return;
    if (Cmd != EVT_MGMT_FRAME) WcnLog("EVT 0x%02x len=%u", Cmd, HLen);

    switch (Cmd) {
    case EVT_SCAN_DONE:
        L->ScanDone = TRUE;
        break;
    case EVT_MGMT_FRAME: {
        PUCHAR P = Buf + CMD_HDR_LEN;
        ULONG Pl = HLen - CMD_HDR_LEN;
        ULONG FrameLen;
        if (Pl < 12) break;
        FrameLen = (ULONG)P[10] | ((ULONG)P[11] << 8);
        if (12 + FrameLen > Pl) break;
        if (P[0] == 4 /* scan */) ParseBeacon(E, P + 12, FrameLen, P[1], (CHAR)P[2], P + 4);
        break;
    }
    case EVT_FW_PWR_DOWN:
        L->PwrAckPending = TRUE;
        break;
    case EVT_CONNECT:
        L->ConnState = (Buf[CMD_HDR_LEN] == 0 || Buf[CMD_HDR_LEN] == 2) ? 2 : 0;
        break;
    case EVT_DISCONNECT:
        L->ConnState = 0;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ commands */

static NTSTATUS Cmd(PWCN_EXT E, UCHAR CmdId, UCHAR Ctx, PVOID Payload, ULONG PLen, ULONG *RspLen)
{
    PLINK L = E->Link;
    PUCHAR T = L->Tx;
    ULONG Total = CMD_HDR_LEN + PLen;
    ULONG Ts, Wait;
    LARGE_INTEGER Now;

    if (Total > 2048) return STATUS_BUFFER_OVERFLOW;
    KeQueryInterruptTime();
    Now.QuadPart = (LONGLONG)KeQueryInterruptTime();
    Ts = (ULONG)(Now.QuadPart / 10000);

    RtlZeroMemory(T, 2048);
    T[0] = (UCHAR)((1 << 4) | (Ctx << 5));
    T[1] = CmdId;
    T[2] = (UCHAR)Total; T[3] = (UCHAR)(Total >> 8);
    T[4] = (UCHAR)Ts; T[5] = (UCHAR)(Ts >> 8); T[6] = (UCHAR)(Ts >> 16); T[7] = (UCHAR)(Ts >> 24);
    if (PLen != 0) RtlCopyMemory(T + CMD_HDR_LEN, Payload, PLen);

    WcnLog("CMD 0x%02x ctx=%u len=%u", CmdId, Ctx, Total);
    L->InCmd = TRUE;
    L->CmdId = CmdId;
    L->CmdTimestamp = Ts;
    L->RspReady = FALSE;

    for (Wait = 0; Wait < 3000; Wait++) {
        if (SblockSend(E, &L->Ch[0], T, Total)) break;
        Poll(E);
        SleepMs(1);
    }
    if (Wait >= 3000) { L->InCmd = FALSE; WcnLog("CMD 0x%02x: could not send (channel not ready)", CmdId); return STATUS_DEVICE_NOT_READY; }

    for (Wait = 0; Wait < 3000; Wait++) {
        Poll(E);
        if (L->RspReady) break;
        SleepMs(1);
    }
    L->InCmd = FALSE;
    if (!L->RspReady) { WcnLog("CMD 0x%02x: response timeout", CmdId); return STATUS_IO_TIMEOUT; }
    if (RspLen != NULL) *RspLen = L->RspLen;
    WcnLog("CMD 0x%02x: response status=%d len=%u", CmdId, (int)(CHAR)L->Rsp[8], L->RspLen);
    if ((CHAR)L->Rsp[8] != 0) return STATUS_UNSUCCESSFUL;
    return STATUS_SUCCESS;
}

static VOID ServicePwrAck(PWCN_EXT E)
{
    PLINK L = E->Link;
    UCHAR Req[2];
    if (!L->PwrAckPending || L->InCmd) return;
    L->PwrAckPending = FALSE;
    Req[0] = 6;     /* FW_PWR_DOWN_ACK */
    Req[1] = 0;     /* not ready to suspend: keep the firmware awake */
    (VOID)Cmd(E, CMD_POWER_SAVE, 0, Req, 2, NULL);
}

static VOID BssName(PWSTR Out, ULONG N)
{
    Out[0] = L'B'; Out[1] = L's'; Out[2] = L's';
    Out[3] = (WCHAR)(L'0' + (N / 10));
    Out[4] = (WCHAR)(L'0' + (N % 10));
    Out[5] = 0;
}

static VOID LogBssList(PWCN_EXT E)
{
    PLINK L = E->Link;
    ULONG I;
    WCHAR Name[6];
    UCHAR Rec[48];

    LogVal(L"ScanCount", L->NBss);
    for (I = 0; I < L->NBss; I++) {
        PBSS B = &L->Bss[I];
        CHAR Txt[33];
        ULONG K;
        for (K = 0; K < B->SsidLen && K < 32; K++) Txt[K] = (B->Ssid[K] >= 32 && B->Ssid[K] < 127) ? (CHAR)B->Ssid[K] : '?';
        Txt[K] = 0;
        WcnLog("BSS %02x:%02x:%02x:%02x:%02x:%02x ch=%u sig=%d dBm sec=%s%s%s ssid=\"%s\"",
               B->Bssid[0], B->Bssid[1], B->Bssid[2], B->Bssid[3], B->Bssid[4], B->Bssid[5],
               B->Channel, (int)B->Signal,
               (B->Flags & 1) ? "WPA2 " : "", (B->Flags & 2) ? "WPA " : "",
               (B->Flags & 7) == 0 ? "open" : ((B->Flags & 3) ? "" : "WEP?"), Txt);
        RtlZeroMemory(Rec, sizeof(Rec));
        RtlCopyMemory(Rec, B->Bssid, 6);
        Rec[6] = B->Channel;
        Rec[7] = (UCHAR)B->Signal;
        Rec[8] = B->Flags;
        Rec[9] = B->SsidLen;
        RtlCopyMemory(Rec + 10, B->Ssid, 32);
        BssName(Name, I);
        LogBin(Name, Rec, sizeof(Rec));
    }
}

/* optional board config (sections 'SC' + size), see mainline sc23xx_load_config */
static VOID LoadBoardConfig(PWCN_EXT E)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Oa;
    IO_STATUS_BLOCK Io;
    FILE_STANDARD_INFORMATION Fi;
    HANDLE H;
    PUCHAR Buf, D;
    ULONG Len, Sec = 1, Rem;
    LARGE_INTEGER Off;
    PUCHAR Payload;

    if (!FileExists(CFG_PATH)) { LogVal(L"BoardConfig", 0); return; }
    RtlInitUnicodeString(&Name, CFG_PATH);
    InitializeObjectAttributes(&Oa, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&H, GENERIC_READ | SYNCHRONIZE, &Oa, &Io, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        LogVal(L"BoardConfig", 0xE0);
        return;
    }
    if (!NT_SUCCESS(ZwQueryInformationFile(H, &Io, &Fi, sizeof(Fi), FileStandardInformation)) ||
        Fi.EndOfFile.QuadPart <= 0 || Fi.EndOfFile.QuadPart > 0x20000) {
        ZwClose(H);
        LogVal(L"BoardConfig", 0xE1);
        return;
    }
    Len = (ULONG)Fi.EndOfFile.QuadPart;
    Buf = (PUCHAR)ExAllocatePoolWithTag(NonPagedPoolNx, Len, TAG);
    if (Buf == NULL) { ZwClose(H); return; }
    Off.QuadPart = 0;
    if (!NT_SUCCESS(ZwReadFile(H, NULL, NULL, NULL, &Io, Buf, Len, &Off, NULL))) {
        ZwClose(H);
        ExFreePoolWithTag(Buf, TAG);
        LogVal(L"BoardConfig", 0xE2);
        return;
    }
    ZwClose(H);

    Payload = (PUCHAR)ExAllocatePoolWithTag(NonPagedPoolNx, 2048, TAG);
    D = Buf;
    Rem = Len;
    while (Rem >= 4 && Payload != NULL) {
        ULONG Size;
        NTSTATUS S;
        if ((USHORT)(D[0] | (D[1] << 8)) != 0x4353) break;
        Size = (ULONG)D[2] | ((ULONG)D[3] << 8);
        D += 4; Rem -= 4;
        if (Size == 0) { Sec++; continue; }
        if (Size > Rem || Size > 1500) break;
        Payload[0] = (UCHAR)Sec; Payload[1] = 0; Payload[2] = 0; Payload[3] = 0;
        RtlCopyMemory(Payload + 4, D, Size);
        S = Cmd(E, CMD_DOWNLOAD_INI, 0, Payload, 4 + Size, NULL);
        if (!NT_SUCCESS(S)) { LogVal(L"BoardConfigFailAt", Sec); break; }
        D += Size; Rem -= Size; Sec++;
    }
    LogVal(L"BoardConfig", 1);
    if (Payload != NULL) ExFreePoolWithTag(Payload, TAG);
    ExFreePoolWithTag(Buf, TAG);
}

/* ------------------------------------------------------------------ entry */

NTSTATUS WcnLinkRun(PWCN_EXT E)
{
    PLINK L;
    ULONG I, T, Rsp;
    NTSTATUS S;
    UCHAR Req[64];
    UCHAR MacBuf[6];
    ULONG Got;
    BOOLEAN Kicked = FALSE;

    L = (PLINK)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(LINK), TAG);
    if (L == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(L, sizeof(*L));
    E->Link = L;
    L->NextSmem = (ULONG)(WCN_SMEM_BASE - WCN_MEM_BASE);

    /* mailbox clock enable (aon apb reg 0x4 bit 2, set alias +0x1000) and state */
    Wr(E->AonApb, 0x4 + 0x1000, 0x4);
    L->OutDepth = (Rd(E->MboxOut, MB_FIFO_DEPTH) & 0xFF) + 1;
    LogVal(L"MboxOutDepth", L->OutDepth);
    LogVal(L"MboxOutSts", Rd(E->MboxOut, MB_FIFO_STS));
    LogVal(L"MboxInSts", Rd(E->MboxIn, MB_FIFO_STS));
    Wr(E->MboxOut, MB_IRQ_MSK, 0x1f);
    Wr(E->MboxOut + MB_SUPP_SPAN, MB_IRQ_MSK, 0x1f);
    Wr(E->MboxIn, MB_IRQ_MSK, 0x7);

    SblockInit(E, &L->Ch[0], CHID_CMD, 4, 2048, 8, 2048);
    SblockInit(E, &L->Ch[1], CHID_DATA0, 512, 512, 512, 1024);
    SblockInit(E, &L->Ch[2], CHID_DATA1, 8, 1664, 64, 1664);

    for (T = 0; T < 150; T++) {
        Poll(E);
        if (L->Ch[0].Inited && L->Ch[1].Inited && L->Ch[2].Inited) break;
        if (T == 50 && L->SmsgCount == 0 && !Kicked) {
            /* no OPEN seen: the boot-time messages may have been lost, open the channels ourselves */
            Kicked = TRUE;
            for (I = 0; I < 3; I++) SmsgSend(E, L->Ch[I].Id, SM_OPEN, SM_OPEN_MAGIC, 0);
        }
        if (E->Stopping) break;
        SleepMs(100);
    }
    WcnLog("LINK channel wait done after %u x 100 ms, smsg seen: %u", T, L->SmsgCount);
    LogVal(L"Ch7Open", L->Ch[0].RemoteOpen); LogVal(L"Ch7Init", L->Ch[0].Inited);
    LogVal(L"Ch8Open", L->Ch[1].RemoteOpen); LogVal(L"Ch8Init", L->Ch[1].Inited);
    LogVal(L"Ch9Open", L->Ch[2].RemoteOpen); LogVal(L"Ch9Init", L->Ch[2].Inited);
    LogVal(L"SmsgCount", L->SmsgCount);
    LogBin(L"SmsgLog", L->SmsgLog, sizeof(L->SmsgLog));
    if (!L->Ch[0].Inited) return STATUS_DEVICE_NOT_READY;

    LoadBoardConfig(E);

    /* firmware info */
    S = Cmd(E, CMD_GET_INFO, 0, NULL, 0, &Rsp);
    LogVal(L"CmdGetInfo", (ULONG)S);
    if (NT_SUCCESS(S) && Rsp >= CMD_HDR_LEN + 24) {
        LogBin(L"FwInfo", L->Rsp + CMD_HDR_LEN, Rsp - CMD_HDR_LEN);
        {
            PULONG Inf = (PULONG)(L->Rsp + CMD_HDR_LEN);
            WcnLog("FWINFO chip_model=0x%08x chip_version=0x%08x fw_version=0x%08x fw_std=0x%08x fw_capa=0x%08x",
                   Inf[0], Inf[1], Inf[2], Inf[3], Inf[4]);
        }
    } else if (!NT_SUCCESS(S)) {
        return S;
    }

    /* world regulatory domain, 2.4 GHz channels 1-13 */
    RtlZeroMemory(Req, sizeof(Req));
    {
        ULONG Rule[7];
        Req[0] = 1;                 /* n_rules */
        Req[4] = '0'; Req[5] = '0'; /* country */
        Rule[0] = 2402000; Rule[1] = 2482000; Rule[2] = 40000; Rule[3] = 0; Rule[4] = 2000; Rule[5] = 0; Rule[6] = 0;
        RtlCopyMemory(Req + 8, Rule, sizeof(Rule));
        S = Cmd(E, CMD_SET_REGDOM, 0, Req, 8 + sizeof(Rule), NULL);
        LogVal(L"CmdRegdom", (ULONG)S);
    }

    /* MAC: stored value, else locally administered and persisted */
    RtlZeroMemory(MacBuf, 6);
    {
        UNICODE_STRING V;
        UCHAR Buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8];
        PKEY_VALUE_PARTIAL_INFORMATION Pi = (PKEY_VALUE_PARTIAL_INFORMATION)Buf;
        HANDLE K = NULL;
        OBJECT_ATTRIBUTES Oa;
        UNICODE_STRING KeyName;
        ULONG GotLen = 0;
        RtlInitUnicodeString(&KeyName, LOG_KEY);
        InitializeObjectAttributes(&Oa, &KeyName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        RtlInitUnicodeString(&V, L"Mac");
        if (NT_SUCCESS(ZwOpenKey(&K, KEY_READ, &Oa))) {
            if (NT_SUCCESS(ZwQueryValueKey(K, &V, KeyValuePartialInformation, Pi, sizeof(Buf), &GotLen)) && Pi->DataLength == 6) {
                RtlCopyMemory(MacBuf, Pi->Data, 6);
            }
            ZwClose(K);
        }
        if ((MacBuf[0] | MacBuf[1] | MacBuf[2] | MacBuf[3] | MacBuf[4] | MacBuf[5]) == 0) {
            LARGE_INTEGER Tm;
            KeQuerySystemTime(&Tm);
            MacBuf[0] = 0x02; MacBuf[1] = 0x53; MacBuf[2] = (UCHAR)(Tm.LowPart >> 24);
            MacBuf[3] = (UCHAR)(Tm.LowPart >> 16); MacBuf[4] = (UCHAR)(Tm.LowPart >> 8); MacBuf[5] = (UCHAR)Tm.LowPart;
            SetVal(L"Mac", REG_BINARY, MacBuf, 6);
        }
    }
    RtlCopyMemory(L->MacAddr, MacBuf, 6);
    LogBin(L"MacUsed", MacBuf, 6);

    /* open the station interface */
    Req[0] = MODE_STATION;
    Req[1] = 0;
    RtlCopyMemory(Req + 2, MacBuf, 6);
    S = Cmd(E, CMD_OPEN, 0, Req, 8, NULL);
    LogVal(L"CmdOpen", (ULONG)S);
    if (!NT_SUCCESS(S)) return S;

    /* active wildcard scan on channels 1-13: mask u32, abort u32, ssids_len u16, ssid list, n5g u16 */
    RtlZeroMemory(Req, sizeof(Req));
    Req[0] = 0xFF; Req[1] = 0x1F;           /* channel mask bits 0..12 */
    Req[8] = 1;                             /* ssids_len = 1 (one wildcard entry) */
    Req[10] = 0;                            /* wildcard SSID, length 0 */
    Req[11] = 0; Req[12] = 0;               /* no 5 GHz channels */
    L->ScanDone = FALSE;
    S = Cmd(E, CMD_SCAN, 0, Req, 13, NULL);
    LogVal(L"CmdScan", (ULONG)S);
    for (T = 0; T < 150 && !L->ScanDone && !E->Stopping; T++) {
        Poll(E);
        ServicePwrAck(E);
        SleepMs(100);
    }
    LogVal(L"ScanFinished", L->ScanDone);
    LogBssList(E);
    LogVal(L"Ch7Rx", L->Ch[0].RxMsgs); LogVal(L"Ch7Tx", L->Ch[0].TxMsgs);
    LogVal(L"Ch8Rx", L->Ch[1].RxMsgs); LogVal(L"Ch9Rx", L->Ch[2].RxMsgs);
    UNREFERENCED_PARAMETER(Got);
    return STATUS_SUCCESS;
}
