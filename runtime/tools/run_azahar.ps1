# Runs RpgMV3DS in Azahar with its window hidden and its sound muted, then prints the runtime log.
#   run_azahar.ps1 [-Cia <file.cia> | -Title <title id low, e.g. 0c79e800>] [-Seconds 120] [-Until "BOOT DONE"] [-Tail 80]
# With -Cia, the CIA is installed and the installed title is booted (what the 3DS does); with -Title,
# an already installed title is booted; with neither, runtime\rpgmv3ds.3dsx runs on its own (no game).
# With both -Cia and -Title, only that title's folder is watched for the install.
# Other Azahar windows (another agent's tests) are left alone: only the processes started here are
# hidden and stopped, and Azahar's settings file isn't touched. The runtime makes no sound in test
# runs (audio is off), so muting Azahar isn't needed.
# -Gdb <port> starts Azahar's GDB stub on that port (tools/pc_sample.py samples where the CPU is).
param([string]$Cia = "", [string]$Title = "", [int]$Seconds = 120, [string]$Until = "BOOT DONE", [int]$Tail = 80, [int]$Gdb = 0)

$azahar = "C:\Modding\3ds\Azahar\azahar.exe"
$logs = "$env:APPDATA\Azahar\sdmc\rpgcia\logs"
# The runtime logs to rpgcia\logs\<build label>\log.txt. This run's log is the newest one written since
# the start by this engine (another agent's run may be writing its own).
function Find-RunLog([datetime]$Since) {
    Get-ChildItem "$logs\*\log.txt" -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -gt $Since } |
        Sort-Object LastWriteTime -Descending |
        Where-Object { (Get-Content $_.FullName -TotalCount 2) -match 'RpgMV3DS runtime' } |
        Select-Object -First 1 -ExpandProperty FullName
}
$log = $null

Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class AzWin {
    public delegate bool EnumProc(IntPtr h, IntPtr p);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr p);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
    // Hides every visible top-level window of the process; returns how many it hid.
    public static int HideAll(int pid) {
        int n = 0;
        EnumWindows((h, p) => {
            uint wpid; GetWindowThreadProcessId(h, out wpid);
            if (wpid == (uint)pid && IsWindowVisible(h)) { ShowWindow(h, 0); n++; }
            return true;
        }, IntPtr.Zero);
        return n;
    }
}
"@

$saved = "$env:APPDATA\Azahar\config\qt-config.ini.rpgmv3ds-original"
if (Test-Path $saved) { "Note: $saved is left from an older version of this script (it held Azahar's settings from before a run)." }
# Two runs would get in each other's way (same log folder, same test save). Refuse to start while an earlier run of RpgMV3DS is still up; other
# Azahar windows (another agent's tests) are not ours and are left alone.
$ours = Get-CimInstance Win32_Process -Filter "Name='azahar.exe'" | Where-Object { $_.CommandLine -match 'rpgmv3ds|0c79e800' }
if ($ours) { "An earlier RpgMV3DS run is still going (Azahar process " + (($ours | ForEach-Object { $_.ProcessId }) -join ', ') + "); stop it first."; exit 1 }
$proc = $null
try {
    $target = "$PSScriptRoot\..\rpgmv3ds.3dsx"
    if ($Cia) {
        # Azahar installs, then waits on a dialog that nobody sees in a hidden window. So wait until
        # the installed file exists and has stopped growing, then close the installer.
        $since = Get-Date
        $inst = Start-Process $azahar -ArgumentList "-i `"$((Resolve-Path $Cia).Path)`"" -WindowStyle Hidden -PassThru
        $app = $null; $lastSize = -1; $stable = 0
        while (((Get-Date) - $since).TotalSeconds -lt 600) {
            Start-Sleep -Seconds 2
            [void][AzWin]::HideAll($inst.Id)
            $tid = if ($Title) { $Title } else { "*" }
            $app = Get-ChildItem "$env:APPDATA\Azahar\sdmc\Nintendo 3DS\*\*\title\00040000\$tid\content\*.app" |
                Where-Object { $_.LastWriteTime -gt $since } | Sort-Object LastWriteTime -Descending | Select-Object -First 1
            if ($inst.HasExited) { break }
            if ($app) {
                if ($app.Length -eq $lastSize) { $stable++ } else { $stable = 0; $lastSize = $app.Length }
                if ($stable -ge 3) { break }
            }
        }
        if (-not $inst.HasExited) { Stop-Process -Id $inst.Id -Force; Start-Sleep -Milliseconds 500 }
        if (-not $app) { "Installing the CIA failed: no newly installed title found."; return }
        "Installed $($app.FullName) ($([int]($app.Length / 1MB)) MB) in $([int]((Get-Date) - $since).TotalSeconds) s."
        $target = $app.FullName
    }
    elseif ($Title) {
        $app = Get-ChildItem "$env:APPDATA\Azahar\sdmc\Nintendo 3DS\*\*\title\00040000\$Title\content\*.app" | Select-Object -First 1
        if (-not $app) { "Title $Title isn't installed in Azahar."; return }
        $target = $app.FullName
    }
    $start = Get-Date
    $azArgs = "`"$target`""
    if ($Gdb) { $azArgs = "-g $Gdb $azArgs" }
    $proc = Start-Process $azahar -ArgumentList $azArgs -WindowStyle Hidden -PassThru
    while (((Get-Date) - $start).TotalSeconds -lt $Seconds -and -not $proc.HasExited) {
        [void][AzWin]::HideAll($proc.Id)      # Qt may show its window after start-up; keep it hidden
        Start-Sleep -Milliseconds 500
        if (-not $log) { $log = Find-RunLog $start }
        if ($Until -and $log -and (Select-String -Path $log -Pattern $Until -Quiet)) { break }
    }
    "Ran for $([int]((Get-Date) - $start).TotalSeconds) s."
}
finally {
    # only our own emulator
    if ($proc -and -not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    if ($inst -and -not $inst.HasExited) { Stop-Process -Id $inst.Id -Force -ErrorAction SilentlyContinue }
}
if (-not $log -and $start) { $log = Find-RunLog $start }
if ($log) { "Log: $log"; Get-Content $log -Tail $Tail } else { "No runtime log: see $env:APPDATA\Azahar\log\azahar_log.txt" }
