// SPDX-License-Identifier: GPL-2.0
/*
 * A plain-text trace file for the driver, written to disk as it happens.
 *
 *   C:\Windows\maliwddm.log
 *
 * Mount the Windows partition from Android and cat /Windows/maliwddm.log.
 *
 * Why a file: the registry trace (MwLog) and the probe journal (MwBc) keep
 * values, not a sequence, and cannot be read from outside Windows without a
 * registry tool. A blank screen that then powers the phone off leaves no
 * other record. Every line here is
 *
 *   [seconds.millis since boot] #sequence I<irql> T<thread> text
 *
 * and every line logged at PASSIVE_LEVEL is on disk (write-through and
 * flushed) before the call returns. So the LAST line of the file is the last
 * thing the driver did before a hang, a bugcheck or a power cut: log "about
 * to touch X" lines BEFORE touching hardware that can wedge the bus.
 *
 * Lines logged above PASSIVE_LEVEL (DPC, ISR) go into a lock-free ring in
 * memory and reach the file with the next PASSIVE_LEVEL line.
 *
 * Also written here:
 *   - everything MwLog writes to the registry (adapter.c), in order;
 *   - everything MwBc writes to the probe journal (probe.c);
 *   - "=== DriverEntry" at load and "=== clean unload" at MwUnload, so a
 *     boot with no "clean unload" before the next "DriverEntry" ended in a
 *     hang, a bugcheck or a power cut.
 *
 * Settings, DWORDs in Services\maliwddm\Parameters:
 *   Trace      1 (default) = log to the file, 0 = off.
 *
 * The file is appended to across boots and cut to zero when it passes
 * MW_TR_MAXBYTES; a boot stops logging after MW_TR_MAXLINES lines.
 */
#include <ntddk.h>
NTSYSAPI NTSTATUS NTAPI ZwFlushBuffersFile(_In_ HANDLE FileHandle, _Out_ PIO_STATUS_BLOCK IoStatusBlock);
#include "maliwddm.h"

#ifndef MW_BUILD
#define MW_BUILD 0
#endif

#ifndef FILE_WRITE_TO_END_OF_FILE
#define FILE_WRITE_TO_END_OF_FILE   0xffffffff
#endif

#define MW_TR_PATH      L"\\SystemRoot\\maliwddm.log"
#define MW_TR_LINE      192             /* one stored line, with its CRLF */
#define MW_TR_RING      256             /* lines held for the next flush */
#define MW_TR_MAXLINES  30000
#define MW_TR_MAXBYTES  (2u * 1024u * 1024u)
#define MW_TR_OPEN_TRIES 8

static CHAR TrRing[MW_TR_RING][MW_TR_LINE];
static USHORT TrLen[MW_TR_RING];
static volatile LONG TrSlot[MW_TR_RING];    /* the line number the slot holds, 0 = none */
static volatile LONG TrHead;                /* lines put so far */
static LONG TrTail;                         /* lines written so far (TrFile held) */
static volatile LONG TrDropped;
static volatile LONG TrOn;
static FAST_MUTEX TrFile;
static HANDLE TrHandle;
static ULONG TrOpenFails;
static CHAR TrBuf[8192];
static KEVENT TrEvent;
static PETHREAD TrThreadObj;
static volatile LONG TrStopReq;

BOOLEAN MwTraceOn(void)
{
    return TrOn != 0;
}

static ULONG TraceSetting(PUNICODE_STRING RegistryPath, PCWSTR Name, ULONG Default)
{
    WCHAR buf[520];
    UNICODE_STRING path, name;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    struct { KEY_VALUE_PARTIAL_INFORMATION Info; ULONG Pad; } v;
    ULONG len, value = Default;

    if (RegistryPath == NULL)
        return Default;
    RtlInitEmptyUnicodeString(&path, buf, sizeof(buf));
    if (!NT_SUCCESS(RtlAppendUnicodeStringToString(&path, RegistryPath)) ||
        !NT_SUCCESS(RtlAppendUnicodeToString(&path, L"\\Parameters")))
        return Default;
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_READ, &oa)))
        return Default;
    RtlInitUnicodeString(&name, Name);
    if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, &v, sizeof(v), &len)) &&
        v.Info.Type == REG_DWORD && v.Info.DataLength == sizeof(ULONG))
        value = *(ULONG UNALIGNED *)v.Info.Data;
    ZwClose(key);
    return value;
}

/* Put one finished line (no CRLF) into the ring, at any IRQL. */
static void TracePut(PCSTR Body)
{
    LONG n;
    ULONG slot;
    ULONG64 ms;
    CHAR *dst;
    size_t len = 0;

    n = InterlockedIncrement(&TrHead);
    if (n > MW_TR_MAXLINES) {
        InterlockedDecrement(&TrHead);
        return;
    }
    slot = (ULONG)(n - 1) % MW_TR_RING;
    dst = TrRing[slot];
    ms = KeQueryInterruptTime() / 10000;
    TrSlot[slot] = 0;
    (void)RtlStringCbPrintfA(dst, MW_TR_LINE - 2, "[%4u.%03u] #%05d I%u T%04x %s",
                             (ULONG)(ms / 1000), (ULONG)(ms % 1000), n,
                             (ULONG)KeGetCurrentIrql(), (ULONG)(ULONG_PTR)PsGetCurrentThreadId(), Body);
    if (!NT_SUCCESS(RtlStringCbLengthA(dst, MW_TR_LINE - 2, &len)))
        len = MW_TR_LINE - 3;
    dst[len++] = '\r';
    dst[len++] = '\n';
    TrLen[slot] = (USHORT)len;
    KeMemoryBarrier();
    TrSlot[slot] = n;
}

static void TraceClose(void)
{
    if (TrHandle != NULL) {
        ZwClose(TrHandle);
        TrHandle = NULL;
    }
}

static BOOLEAN TraceOpen(void)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(MW_TR_PATH);
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION fsi;
    NTSTATUS st;

    if (TrHandle != NULL)
        return TRUE;
    if (TrOpenFails >= MW_TR_OPEN_TRIES)
        return FALSE;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&TrHandle, FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                      &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      FILE_OPEN_IF,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH,
                      NULL, 0);
    if (!NT_SUCCESS(st)) {
        TrHandle = NULL;
        TrOpenFails++;
        return FALSE;
    }
    /* Too big: cut it to zero, the next write lands at the start. */
    if (NT_SUCCESS(ZwQueryInformationFile(TrHandle, &iosb, &fsi, sizeof(fsi), FileStandardInformation)) &&
        fsi.EndOfFile.QuadPart > (LONGLONG)MW_TR_MAXBYTES) {
        FILE_END_OF_FILE_INFORMATION eof;
        eof.EndOfFile.QuadPart = 0;
        (void)ZwSetInformationFile(TrHandle, &iosb, &eof, sizeof(eof), FileEndOfFileInformation);
    }
    return TRUE;
}

static BOOLEAN TraceWrite(ULONG Bytes)
{
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER off;
    NTSTATUS st;

    off.LowPart = FILE_WRITE_TO_END_OF_FILE;
    off.HighPart = -1;
    st = ZwWriteFile(TrHandle, NULL, NULL, NULL, &iosb, TrBuf, Bytes, &off, NULL);
    if (!NT_SUCCESS(st)) {
        TraceClose();
        TrOpenFails++;
        return FALSE;
    }
    return TRUE;
}

/* The ring to the file. PASSIVE_LEVEL only, with TrFile held. */
static void TraceDrain(void)
{
    LONG head = TrHead;
    LONG n;
    ULONG used = 0;
    BOOLEAN wrote = FALSE;

    if (TrTail >= head)
        return;
    if (!TraceOpen())
        return;
    if (head - TrTail > MW_TR_RING) {
        InterlockedAdd(&TrDropped, head - TrTail - MW_TR_RING);
        TrTail = head - MW_TR_RING;
    }
    for (n = TrTail + 1; n <= head; n++) {
        ULONG slot = (ULONG)(n - 1) % MW_TR_RING;
        ULONG len;

        if (TrSlot[slot] != n) {
            /* Still being written by another CPU: leave it for the next flush. */
            break;
        }
        len = TrLen[slot];
        if (used + len > sizeof(TrBuf)) {
            if (!TraceWrite(used))
                return;
            wrote = TRUE;
            used = 0;
        }
        RtlCopyMemory(TrBuf + used, TrRing[slot], len);
        used += len;
        TrTail = n;
    }
    if (used != 0) {
        if (!TraceWrite(used))
            return;
        wrote = TRUE;
    }
    if (wrote) {
        IO_STATUS_BLOCK iosb;
        (void)iosb;     /* FILE_WRITE_THROUGH already forced it; no flush request that could stall the boot */
    }
}

/* The only context that touches the file once the thread runs: the loading
 * thread never waits on file I/O, so the log cannot be what hangs the boot. */
static VOID TraceThread(PVOID Ctx)
{
    LARGE_INTEGER to;

    UNREFERENCED_PARAMETER(Ctx);
    to.QuadPart = -2000000;     /* 200 ms */
    for (;;) {
        (void)KeWaitForSingleObject(&TrEvent, Executive, KernelMode, FALSE, &to);
        ExAcquireFastMutex(&TrFile);
        TraceDrain();
        ExReleaseFastMutex(&TrFile);
        if (TrStopReq)
            break;
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* To disk now, if this context can do file I/O at all. */
void MwTraceFlush(void)
{
    if (!TrOn)
        return;
    if (TrThreadObj != NULL) {
        if (KeGetCurrentIrql() <= DISPATCH_LEVEL)
            KeSetEvent(&TrEvent, IO_NO_INCREMENT, FALSE);
        return;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || KeAreAllApcsDisabled())
        return;
    ExAcquireFastMutex(&TrFile);
    TraceDrain();
    ExReleaseFastMutex(&TrFile);
}

void MwTrace(PCSTR Fmt, ...)
{
    CHAR body[MW_TR_LINE - 48];
    va_list ap;

    if (!TrOn)
        return;
    va_start(ap, Fmt);
    (void)RtlStringCbVPrintfA(body, sizeof(body), Fmt, ap);
    va_end(ap);
    TracePut(body);
    MwTraceFlush();
}

/* From DriverEntry, first thing. */
void MwTraceInit(PUNICODE_STRING RegistryPath)
{
    RTL_OSVERSIONINFOW vi = { sizeof(vi) };

    ExInitializeFastMutex(&TrFile);
    if (TraceSetting(RegistryPath, L"Trace", 1) == 0)
        return;
    KeInitializeEvent(&TrEvent, SynchronizationEvent, FALSE);
    TrOn = 1;
    {
        HANDLE h;
        OBJECT_ATTRIBUTES oa;

        InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, TraceThread, NULL))) {
            if (!NT_SUCCESS(ObReferenceObjectByHandle(h, SYNCHRONIZE, *PsThreadType, KernelMode,
                                                      (PVOID *)&TrThreadObj, NULL)))
                TrThreadObj = NULL;
            ZwClose(h);
        }
    }
    (void)RtlGetVersion(&vi);
    MwTrace("=== DriverEntry: maliwddm build %u, Windows %u.%u.%u", (ULONG)MW_BUILD,
            vi.dwMajorVersion, vi.dwMinorVersion, vi.dwBuildNumber);
    if (!TrHandle)
        MwTrace("trace file %ws %s", MW_TR_PATH, TrOpenFails ? "NOT writable yet (kept in memory, retried)" : "open");
}

/* From MwUnload. */
void MwTraceStop(void)
{
    if (!TrOn)
        return;
    MwTrace("=== clean unload (dropped %d lines)", TrDropped);
    if (TrThreadObj != NULL) {
        TrStopReq = 1;
        KeSetEvent(&TrEvent, IO_NO_INCREMENT, FALSE);
        (void)KeWaitForSingleObject(TrThreadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(TrThreadObj);
        TrThreadObj = NULL;
    }
    ExAcquireFastMutex(&TrFile);
    TraceDrain();
    TraceClose();
    ExReleaseFastMutex(&TrFile);
    TrOn = 0;
}
