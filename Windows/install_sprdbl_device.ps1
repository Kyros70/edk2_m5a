# Creates the ROOT\SPRDBL device and binds sprdbl.inf to it (what "devcon install" does).
# Needed because the pnputil on this Windows build has no /add-device.
$ErrorActionPreference = 'Stop'
Write-Host ("PowerShell: PROCESSOR_ARCHITECTURE=" + $env:PROCESSOR_ARCHITECTURE + " PROCESSOR_ARCHITEW6432=" + $env:PROCESSOR_ARCHITEW6432 + " 64bit=" + [Environment]::Is64BitProcess)
# SetupAPI refuses to register devices from a 32-bit (WOW64) process (error 0xE0000235):
# if this is one, run the same script again with the native PowerShell.
if (($env:PROCESSOR_ARCHITEW6432 -or -not [Environment]::Is64BitProcess) -and -not $env:SPRDBL_RELAUNCHED) {
    $native = Join-Path $env:windir 'sysnative\WindowsPowerShell\v1.0\powershell.exe'
    if (Test-Path $native) {
        Write-Host "32-bit PowerShell detected, relaunching with the native one: $native"
        $env:SPRDBL_RELAUNCHED = '1'
        & $native -NoProfile -ExecutionPolicy Bypass -File $MyInvocation.MyCommand.Path
        exit $LASTEXITCODE
    }
}
$src = Split-Path -Parent $MyInvocation.MyCommand.Path
$inf = Join-Path $src 'sprdbl.inf'
$hwid = 'ROOT\SPRDBL'

$have = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains $hwid }
if ($have) {
    Write-Host "Device already exists: $($have.InstanceId) ($($have.Status))"
    pnputil /restart-device $have.InstanceId
    exit 0
}

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class RootDev {
    [StructLayout(LayoutKind.Sequential)]
    public struct SP_DEVINFO_DATA { public int cbSize; public Guid ClassGuid; public int DevInst; public IntPtr Reserved; }
    [DllImport("setupapi.dll", SetLastError = true)]
    static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid g, IntPtr h);
    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool SetupDiCreateDeviceInfoW(IntPtr s, string name, ref Guid g, string desc, IntPtr h, int flags, ref SP_DEVINFO_DATA d);
    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr s, ref SP_DEVINFO_DATA d, int prop, byte[] buf, int size);
    [DllImport("setupapi.dll", SetLastError = true)]
    static extern bool SetupDiCallClassInstaller(int fn, IntPtr s, ref SP_DEVINFO_DATA d);
    [DllImport("setupapi.dll")]
    static extern bool SetupDiDestroyDeviceInfoList(IntPtr s);
    [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr h, string hwid, string inf, int flags, out bool reboot);

    public static string Create(string hwid, string inf) {
        Guid cls = new Guid("4d36e97d-e325-11ce-9fc3-0800200c9a66");
        IntPtr set = SetupDiCreateDeviceInfoList(ref cls, IntPtr.Zero);
        if (set == new IntPtr(-1)) return "CreateDeviceInfoList failed " + Marshal.GetLastWin32Error();
        SP_DEVINFO_DATA d = new SP_DEVINFO_DATA();
        d.cbSize = Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
        if (!SetupDiCreateDeviceInfoW(set, "SYSTEM", ref cls, null, IntPtr.Zero, 1, ref d))
            return "CreateDeviceInfo failed " + Marshal.GetLastWin32Error();
        byte[] mz = Encoding.Unicode.GetBytes(hwid + "\0\0");
        if (!SetupDiSetDeviceRegistryPropertyW(set, ref d, 1, mz, mz.Length))
            return "SetHardwareId failed " + Marshal.GetLastWin32Error();
        if (!SetupDiCallClassInstaller(0x19, set, ref d))
            return "RegisterDevice failed " + Marshal.GetLastWin32Error();
        SetupDiDestroyDeviceInfoList(set);
        bool reboot;
        if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hwid, inf, 1, out reboot))
            return "UpdateDriver failed " + Marshal.GetLastWin32Error();
        return reboot ? "OK reboot required" : "OK";
    }
}
'@
$r = [RootDev]::Create($hwid, $inf)
Write-Host $r
if ($r -like '*-536870347*') { Write-Host 'Error 0xE0000235 = still running as a 32-bit process; send me the PowerShell: line above.' }
if ($r -notlike 'OK*') { exit 1 }
