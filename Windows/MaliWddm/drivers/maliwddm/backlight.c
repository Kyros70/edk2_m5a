// SPDX-License-Identifier: GPL-2.0
/*
 * maliwddm: the backlight of a MIPI DSI panel, and Windows' brightness
 * control for it (Settings > System > Display > Brightness, the quick
 * settings slider, the brightness keys).
 *
 * Which mechanism. Windows shows a brightness slider for an internal panel
 * whose brightness it can set, by one of two routes: the display miniport
 * exposes the brightness interface (DxgkDdiQueryInterface with
 * GUID_DEVINTERFACE_BRIGHTNESS_2 or GUID_DEVINTERFACE_BRIGHTNESS) for a child
 * reported as D3DKMDT_VOT_INTERNAL, or ACPI _BCL/_BCM/_BQC on an output
 * device under the adapter whose _ADR the driver reports. This driver takes
 * the first. The ACPI route needs _DOD and output devices under GPU0, which
 * Windows evaluates whatever driver is bound to GPU0 and checks against the
 * driver's child IDs (edk2-rk3576 Gpu.asl keeps the EDID in a private object
 * for that reason), and it would put a per-step ACPI evaluation under a
 * smooth ramp. With the interface, the driver that already owns the panel
 * owns its backlight too, and nothing changes for an HDMI board.
 *
 * How the PWM is reached. The firmware (edk2-rk3576) adds the backlight PWM
 * channel's 4 KiB register block to GPU0's _CRS as a second memory resource,
 * only when the screen it hands over is a MIPI DSI panel whose backlight it
 * lit (Gpu.asl, BLPR). So that resource is the whole signal: with it the
 * child is an internal panel with brightness, without it (CM5-IO, ROCK 4D,
 * the TaishanPi 3M with no screen or with HDMI as its screen) the child is
 * HDMI and QueryInterface refuses the brightness GUIDs, as before. Mapping a
 * resource the PnP manager assigned, not an address the driver knows, keeps
 * the board's choice of channel in the firmware; and MMIO, not an ACPI
 * method with an OperationRegion, lets the ramp below write from a DPC.
 *
 * The channel is a PWM v4 block (RK3576 TRM part 1, 34.6; the register
 * comments of the mainline-bound pwm-rockchip-v4 driver): VERSION at 0x00,
 * ENABLE at 0x04 (bit 0 clock enable, bit 1 enable, bit 2 CTRL_UPDATE_EN,
 * write mask in the top half), PERIOD at 0x10 and DUTY at 0x14, in cycles of
 * the PWM clock. DUTY is a shadow register: a new value takes effect when 1
 * is written to CTRL_UPDATE_EN. Linux changes a running backlight the same
 * way (PERIOD, DUTY, OFFSET, CTRL, then CTRL_UPDATE_EN); here PERIOD, OFFSET
 * and CTRL stay as the firmware set them, so only DUTY and the commit are
 * written. The firmware left the channel running in continuous mode at the
 * brightness chosen in its setup, which is where Windows starts from: the
 * level is read back from DUTY / PERIOD.
 *
 * Smooth steps: a change is spread over BL_RAMP_TICKS timer ticks (about
 * 120 ms) unless Windows turns smoothing off (SetBrightnessState). The
 * driver says it smooths (DXGK_BRIGHTNESS_CAPS.SmoothBrightness), so Windows
 * sends the level it wants, not a staircase of its own.
 *
 * Levels are percent of the period, 10 to 100: the same numbers as the
 * firmware's setting, and no 0, which is a black screen. Windows keeps the
 * level the user chose in its power settings and sets it again at every
 * start; the firmware's setting is only where each start begins.
 */
#include "maliwddm.h"

/* FreeYond M5A (UMS9230): the backlight is the AON PWM channel 2 (kernel: pwms 2, scale 1023),
 * the same register block sprdpwrkey drives for the 0..255 brightness (HKLM\\SOFTWARE\\SprdPwrKey).
 * The slider's percent maps to the 0..255 Android level and then to the panel's PWM duty table. */
#define PWM_PA                  0x643F0040ULL
#define PWM_REG_DUTY            0x08u
#define PWM_DUTY_MASK           0xFFFFu
#define BL_MAP_SIZE             0x20u

#define BL_LEVEL_MIN            2u
#define BL_LEVEL_MAX            100u
#define BL_RAMP_TICKS           8u
#define BL_TICK_100NS           (-150000LL)     /* 15 ms, about one clock tick */

static const USHORT g_Levels[256] = {
    0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 18,
    19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 31, 33, 35, 37, 39,
    41, 43, 45, 47, 48, 50, 52, 54, 56, 58, 60, 62, 64, 67, 69, 72,
    74, 76, 78, 80, 82, 84, 86, 88, 90, 92, 94, 96, 98, 100, 102, 104,
    107, 109, 112, 114, 116, 118, 120, 122, 124, 126, 128, 130, 132, 134, 136, 138,
    140, 142, 144, 147, 149, 151, 154, 156, 158, 160, 162, 164, 166, 168, 170, 172,
    175, 178, 181, 184, 187, 190, 193, 196, 199, 203, 205, 208, 211, 214, 217, 220,
    223, 226, 229, 234, 237, 240, 243, 247, 250, 253, 256, 259, 263, 266, 269, 270,
    274, 277, 280, 283, 287, 290, 294, 297, 300, 303, 307, 310, 314, 318, 325, 329,
    334, 339, 340, 343, 347, 350, 354, 358, 365, 369, 374, 380, 382, 385, 389, 392,
    396, 400, 407, 411, 416, 422, 426, 430, 434, 438, 442, 446, 452, 457, 460, 464,
    470, 474, 480, 486, 492, 498, 504, 508, 512, 516, 522, 527, 532, 536, 540, 545,
    550, 555, 561, 568, 574, 579, 584, 589, 594, 600, 605, 610, 615, 620, 625, 630,
    635, 641, 647, 652, 657, 662, 667, 673, 688, 694, 700, 706, 712, 716, 720, 725,
    730, 735, 740, 746, 752, 758, 764, 770, 776, 782, 790, 798, 810, 820, 830, 840,
    850, 860, 870, 880, 890, 900, 920, 940, 950, 960, 970, 980, 990, 1010, 1020, 1023,
};

/* GUID_DEVINTERFACE_BRIGHTNESS and _2 (dispmprt.h). Kept here so that this
 * file does not need INITGUID for the WDK's copies. */
static const GUID BlGuid1 = { 0xFDE5BBA4, 0xB3F9, 0x46FB, { 0xBD, 0xAA, 0x07, 0x28, 0xCE, 0x31, 0x00, 0xB4 } };
static const GUID BlGuid2 = { 0x148A3C98, 0x0ECD, 0x465A, { 0xB6, 0x34, 0xB0, 0x5F, 0x19, 0x5F, 0x77, 0x39 } };

static __inline void BlWrite(MW_ADAPTER *A, ULONG Off, ULONG V)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(A->BlVa + Off), V);
}

/* Windows slider percent -> Android level 0..255: the AOSP brightness slider curve (HLG, BrightnessUtils.convertGammaToLinear), so the slider feels the same as on Android. Never 0 above 0%. */
static const UCHAR g_Curve[101] = {
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2,
    2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8,
    9, 9, 10, 10, 11, 12, 12, 13, 14, 14, 15, 16, 16, 17, 18, 19,
    20, 20, 21, 22, 23, 24, 25, 26, 27, 29, 30, 31, 33, 34, 36, 37,
    39, 41, 43, 45, 48, 50, 53, 55, 58, 61, 64, 68, 71, 75, 79, 83,
    87, 92, 97, 102, 108, 114, 120, 126, 133, 141, 148, 157, 165, 174, 184, 194,
    205, 217, 229, 241, 255,
};

static __inline ULONG BlRead(MW_ADAPTER *A, ULONG Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(A->BlVa + Off));
}

static void BlSetDuty(MW_ADAPTER *A, ULONG Duty)
{
    if (A->BlVa == NULL)
        return;
    Duty &= PWM_DUTY_MASK;
    if (Duty == A->BlDuty)
        return;
    BlWrite(A, PWM_REG_DUTY, Duty);
    KeMemoryBarrier();
    A->BlDuty = Duty;
}

static ULONG BlLevelDuty(MW_ADAPTER *A, ULONG Level)
{
    UNREFERENCED_PARAMETER(A);
    if (Level > 100)
        Level = 100;
    return g_Levels[g_Curve[Level]];
}

static UCHAR BlDutyToLevel(ULONG Duty)
{
    ULONG best = 0, bestDiff = 0xFFFFFFFFu, i;
    ULONG bestP = BL_LEVEL_MAX, bestPDiff = 0xFFFFFFFFu, p;
    for (i = 0; i < 256; i++) {
        ULONG d = g_Levels[i];
        ULONG diff = d > Duty ? d - Duty : Duty - d;
        if (diff < bestDiff) { bestDiff = diff; best = i; }
    }
    for (p = BL_LEVEL_MIN; p <= BL_LEVEL_MAX; p++) {
        ULONG a = g_Curve[p];
        ULONG diff = a > best ? a - best : best - a;
        if (diff < bestPDiff) { bestPDiff = diff; bestP = p; }
    }
    return (UCHAR)bestP;
}

static UCHAR BlClamp(ULONG Level)
{
    if (Level < BL_LEVEL_MIN)
        return BL_LEVEL_MIN;
    if (Level > BL_LEVEL_MAX)
        return BL_LEVEL_MAX;
    return (UCHAR)Level;
}

/* One step of a ramp, from the timer's DPC. */
static VOID BlRampDpc(PKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2)
{
    MW_ADAPTER *a = (MW_ADAPTER *)Context;
    KIRQL irql;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    KeAcquireSpinLock(&a->BlLock, &irql);
    if (a->BlVa != NULL && a->BlTick < BL_RAMP_TICKS) {
        LONG64 from = a->BlFrom, to = a->BlTarget;
        a->BlTick++;
        BlSetDuty(a, (ULONG)(from + (to - from) * a->BlTick / BL_RAMP_TICKS));
        if (a->BlTick < BL_RAMP_TICKS) {
            LARGE_INTEGER due;
            due.QuadPart = BL_TICK_100NS;
            KeSetTimer(&a->BlTimer, due, &a->BlDpc);
        }
    }
    KeReleaseSpinLock(&a->BlLock, irql);
}

/* Head for Duty: at once, or over a ramp. Called with BlLock held. */
static void BlGoLocked(MW_ADAPTER *A, ULONG Duty, BOOLEAN Smooth)
{
    A->BlTarget = Duty;
    if (!Smooth || Duty == A->BlDuty) {
        KeCancelTimer(&A->BlTimer);
        A->BlTick = BL_RAMP_TICKS;
        BlSetDuty(A, Duty);
        return;
    }
    A->BlFrom = A->BlDuty;
    A->BlTick = 0;
    A->BlRamps++;
    {
        LARGE_INTEGER due;
        due.QuadPart = BL_TICK_100NS;
        KeSetTimer(&A->BlTimer, due, &A->BlDpc);
    }
}

/* ---- the brightness interface (PASSIVE_LEVEL, all of it) ---- */

static VOID BlReference(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

static NTSTATUS BlGetPossible(PVOID Context, ULONG BufferSize, PUCHAR LevelCount, PUCHAR Levels)
{
    ULONG step, n = 0;
    UNREFERENCED_PARAMETER(Context);

    /* Every percent if the buffer takes it (dxgkrnl's is 101 or more), else
     * the tens. */
    if (BufferSize >= BL_LEVEL_MAX - BL_LEVEL_MIN + 1)
        step = 1;
    else if (BufferSize >= (BL_LEVEL_MAX - BL_LEVEL_MIN) / 10 + 1)
        step = 10;
    else
        return STATUS_BUFFER_TOO_SMALL;
    for (ULONG l = BL_LEVEL_MIN; l <= BL_LEVEL_MAX; l += step)
        Levels[n++] = (UCHAR)l;
    *LevelCount = (UCHAR)n;
    return STATUS_SUCCESS;
}

static NTSTATUS BlSet(PVOID Context, UCHAR Brightness)
{
    MW_ADAPTER *a = (MW_ADAPTER *)Context;
    KIRQL irql;
    UCHAR level = BlClamp(Brightness);

    KeAcquireSpinLock(&a->BlLock, &irql);
    if (a->BlVa == NULL) {
        KeReleaseSpinLock(&a->BlLock, irql);
        return STATUS_DEVICE_NOT_READY;
    }
    a->BlLevel = level;
    a->BlSets++;
    /* Powered down: remembered, shown when the panel is powered up. */
    if (!a->BlOff)
        BlGoLocked(a, BlLevelDuty(a, level), a->BlSmooth);
    KeReleaseSpinLock(&a->BlLock, irql);
    return STATUS_SUCCESS;
}

static NTSTATUS BlGet(PVOID Context, PUCHAR Brightness)
{
    MW_ADAPTER *a = (MW_ADAPTER *)Context;
    if (a->BlVa != NULL && !a->BlOff && a->BlTick >= BL_RAMP_TICKS) {
        ULONG duty = BlRead(a, PWM_REG_DUTY) & PWM_DUTY_MASK;
        if (duty != 0 && duty != a->BlDuty) {
            a->BlDuty = duty;
            a->BlLevel = BlClamp(BlDutyToLevel(duty));
        }
    }
    *Brightness = a->BlLevel;
    return STATUS_SUCCESS;
}

static NTSTATUS BlGetCaps(PVOID Context, DXGK_BRIGHTNESS_CAPS *Caps)
{
    UNREFERENCED_PARAMETER(Context);
    Caps->Value = 0;
    Caps->SmoothBrightness = 1;     /* BlGoLocked ramps */
    return STATUS_SUCCESS;
}

static NTSTATUS BlSetState(PVOID Context, DXGK_BRIGHTNESS_STATE *State)
{
    MW_ADAPTER *a = (MW_ADAPTER *)Context;
    a->BlSmooth = State->SmoothBrightness != 0;
    return STATUS_SUCCESS;
}

/* Content-adaptive backlight: not offered (no AdaptiveBrightness cap), so
 * there is nothing to optimise and the effective level is the one set. */
static NTSTATUS BlSetOptimization(PVOID Context, DXGK_BACKLIGHT_OPTIMIZATION_LEVEL Level)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Level);
    return STATUS_SUCCESS;
}

static NTSTATUS BlGetReduction(PVOID Context, DXGK_BACKLIGHT_INFO *Info)
{
    MW_ADAPTER *a = (MW_ADAPTER *)Context;
    USHORT v = (USHORT)((ULONG)a->BlLevel * 0xFFFF / 100);

    Info->BacklightUsersetting = v;
    Info->BacklightEffective = v;
    for (ULONG i = 0; i < 256; i++) {
        USHORT g = (USHORT)(i * 0x101);
        Info->GammaRamp.Red[i] = g;
        Info->GammaRamp.Green[i] = g;
        Info->GammaRamp.Blue[i] = g;
    }
    return STATUS_SUCCESS;
}

NTSTATUS MwBacklightQueryInterface(MW_ADAPTER *A, PQUERY_INTERFACE Qi)
{
    if (A->BlVa == NULL || Qi->InterfaceType == NULL || Qi->Interface == NULL)
        return STATUS_NOT_SUPPORTED;

    if (RtlCompareMemory(Qi->InterfaceType, &BlGuid2, sizeof(GUID)) == sizeof(GUID)) {
        DXGK_BRIGHTNESS_INTERFACE_2 *b = (DXGK_BRIGHTNESS_INTERFACE_2 *)Qi->Interface;
        if (Qi->Version < DXGK_BRIGHTNESS_INTERFACE_VERSION_2 || Qi->Size < sizeof(*b))
            return STATUS_NOT_SUPPORTED;
        RtlZeroMemory(b, sizeof(*b));
        b->Size = sizeof(*b);
        b->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_2;
        b->Context = A;
        b->InterfaceReference = BlReference;
        b->InterfaceDereference = BlReference;
        b->GetPossibleBrightness = BlGetPossible;
        b->SetBrightness = BlSet;
        b->GetBrightness = BlGet;
        b->GetBrightnessCaps = BlGetCaps;
        b->SetBrightnessState = BlSetState;
        b->SetBacklightOptimization = BlSetOptimization;
        b->GetBacklightReduction = BlGetReduction;
        MwLog(A, L"BacklightInterface", 2);
        return STATUS_SUCCESS;
    }
    if (RtlCompareMemory(Qi->InterfaceType, &BlGuid1, sizeof(GUID)) == sizeof(GUID)) {
        DXGK_BRIGHTNESS_INTERFACE *b = (DXGK_BRIGHTNESS_INTERFACE *)Qi->Interface;
        if (Qi->Version < DXGK_BRIGHTNESS_INTERFACE_VERSION_1 || Qi->Size < sizeof(*b))
            return STATUS_NOT_SUPPORTED;
        RtlZeroMemory(b, sizeof(*b));
        b->Size = sizeof(*b);
        b->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
        b->Context = A;
        b->InterfaceReference = BlReference;
        b->InterfaceDereference = BlReference;
        b->GetPossibleBrightness = BlGetPossible;
        b->SetBrightness = BlSet;
        b->GetBrightness = BlGet;
        MwLog(A, L"BacklightInterface", 1);
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_SUPPORTED;
}

/* ---- start, stop, power ---- */

/* The M5A always has its internal MIPI DSI panel and PWM backlight. */
BOOLEAN MwBacklightPresent(MW_ADAPTER *A)
{
    UNREFERENCED_PARAMETER(A);
    return TRUE;
}

/* PASSIVE_LEVEL, from StartDevice. Maps the AON PWM backlight channel
 * so display.c reports D3DKMDT_VOT_INTERNAL and Windows 11
 * exposes the native Quick Settings / Settings brightness slider. */
void MwBacklightStart(MW_ADAPTER *A)
{
    PHYSICAL_ADDRESS pa;
    ULONG status;
    PUCHAR va;

    KeInitializeSpinLock(&A->BlLock);
    KeInitializeTimer(&A->BlTimer);
    KeInitializeDpc(&A->BlDpc, BlRampDpc, A);
    A->BlVa = NULL;
    A->BlOff = FALSE;
    A->BlSmooth = TRUE;
    A->BlTick = BL_RAMP_TICKS;

    if (MwSetting(A, L"Backlight", 1) == 0) {
        MwLog(A, L"Backlight", 0);
        return;
    }
    pa.QuadPart = (LONGLONG)PWM_PA;
    va = (PUCHAR)MmMapIoSpaceEx(pa, BL_MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (va == NULL) {
        MwLog(A, L"Fail_Backlight", 2);
        return;
    }
    status = READ_REGISTER_ULONG((volatile ULONG *)(va + PWM_REG_DUTY));
    MwLog(A, L"BacklightPwmDuty", status);
    if (status == 0xFFFFFFFFu) {
        MmUnmapIoSpace(va, BL_MAP_SIZE);
        MwLog(A, L"Fail_Backlight", 3);
        return;
    }
    A->BlPeriod = 1023;
    A->BlDuty = status & PWM_DUTY_MASK;
    A->BlLevel = BlClamp(BlDutyToLevel(A->BlDuty));
    A->BlTarget = A->BlDuty;
    A->BlVa = va;
    MwLog(A, L"BacklightFirmwareLevel", A->BlLevel);
    MwLog(A, L"Backlight", 1);
}

/* The ramp stops where it was going; the backlight stays lit at that level
 * for whoever has the screen next (Basic Display, or the next start), which
 * then reads it back as the firmware's. */
void MwBacklightStop(MW_ADAPTER *A)
{
    KIRQL irql;
    PUCHAR va;

    if (A->BlVa == NULL)
        return;
    /* A ramp step that is already running sees BlTick at the end and
     * neither writes nor arms the timer again. */
    KeAcquireSpinLock(&A->BlLock, &irql);
    A->BlTick = BL_RAMP_TICKS;
    KeReleaseSpinLock(&A->BlLock, irql);
    KeCancelTimer(&A->BlTimer);
    KeFlushQueuedDpcs();
    /* Lit again even if Windows had the panel powered down: whoever takes
     * the screen next (Basic Display after a driver update) does not know
     * about the backlight and would show a dark screen. */
    KeAcquireSpinLock(&A->BlLock, &irql);
    if (A->BlOff)
        BlSetDuty(A, BlLevelDuty(A, A->BlLevel));
    A->BlOff = FALSE;
    va = A->BlVa;
    A->BlVa = NULL;
    KeReleaseSpinLock(&A->BlLock, irql);
    MwLog(A, L"BacklightSets", A->BlSets);
    MwLog(A, L"BacklightRamps", A->BlRamps);
    MwLog(A, L"BacklightLastLevel", A->BlLevel);
    MmUnmapIoSpace(va, BL_MAP_SIZE);
}

/* The panel's power, from SetPowerState on the child: off when Windows
 * turns the display off (idle timeout, the power button set to "turn off
 * the display"), so a blank screen is a dark one; back at the level set
 * when it turns it on again. */
void MwBacklightPower(MW_ADAPTER *A, BOOLEAN On)
{
    KIRQL irql;

    if (A->BlVa == NULL)
        return;
    KeAcquireSpinLock(&A->BlLock, &irql);
    if (A->BlVa != NULL && A->BlOff == On) {
        A->BlOff = !On;
        BlGoLocked(A, On ? BlLevelDuty(A, A->BlLevel) : 0, On && A->BlSmooth);
    }
    KeReleaseSpinLock(&A->BlLock, irql);
}
