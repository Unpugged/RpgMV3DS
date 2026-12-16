# Runs RpgMV3DS in Azahar with its window hidden and its sound muted, then prints the runtime log.
#   run_azahar.ps1 [-Cia <file.cia> | -Title <title id low, e.g. 0c79e800>] [-Seconds 120] [-Until "BOOT DONE"] [-Tail 80]
# With -Cia, the CIA is installed and the installed title is booted (what the 3DS does); with -Title,
# an already installed title is booted; with neither, runtime\rpgmv3ds.3dsx runs on its own (no game).
# Azahar's own settings are changed only for the run (volume 0, no close prompt) and put back after.
param([string]$Cia = "", [string]$Title = "", [int]$Seconds = 120, [string]$Until = "BOOT DONE", [int]$Tail = 80)

$azahar = "C:\Modding\3ds\Azahar\azahar.exe"
$log = "$env:APPDATA\Azahar\sdmc\rpgcia\rpgmv3ds\log.txt"
$config = "$env:APPDATA\Azahar\config\qt-config.ini"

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

function Set-Ini([string[]]$lines, [string]$key, [string]$value) {
    $out = @(); $found = $false
    foreach ($l in $lines) {
        if ($l -like "$key\default=*") { $out += "$key\default=false" }
        elseif ($l -like "$key=*") { $out += "$key=$value"; $found = $true }
        else { $out += $l }
    }
    return ,$out
}

Get-Process azahar -ErrorAction SilentlyContinue | Stop-Process -Force
# The original settings are kept on disk too: if a run is ever killed before it restores them,
# the next run puts them back first.
$saved = "$config.rpgmv3ds-original"
if (Test-Path $saved) { Copy-Item $saved $config -Force } else { Copy-Item $config $saved }
$backup = [IO.File]::ReadAllBytes($config)   # exact bytes, restored in finally
try {
    $lines = Get-Content $config
    $lines = Set-Ini $lines "volume" "0"
    $lines = Set-Ini $lines "confirmClose" "false"
    [IO.File]::WriteAllLines($config, $lines, (New-Object Text.UTF8Encoding $false))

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
            $app = Get-ChildItem "$env:APPDATA\Azahar\sdmc\Nintendo 3DS\*\*\title\00040000\*\content\*.app" |
                Where-Object { $_.LastWriteTime -gt $since } | Sort-Object LastWriteTime -Descending | Select-Object -First 1
            if ($inst.HasExited) { break }
            if ($app) {
                if ($app.Length -eq $lastSize) { $stable++ } else { $stable = 0; $lastSize = $app.Length }
                if ($stable -ge 3) { break }
            }
        }
        if (-not $inst.HasExited) { Stop-Process -Id $inst.Id -Force; Start-Sleep -Milliseconds 500 }
        if (-not $app) { "Installing the CIA failed: no newly installed title found."; exit 1 }
        "Installed $($app.FullName) ($([int]($app.Length / 1MB)) MB) in $([int]((Get-Date) - $since).TotalSeconds) s."
        $target = $app.FullName
    }
    elseif ($Title) {
        $app = Get-ChildItem "$env:APPDATA\Azahar\sdmc\Nintendo 3DS\*\*\title\00040000\$Title\content\*.app" | Select-Object -First 1
        if (-not $app) { "Title $Title isn't installed in Azahar."; exit 1 }
        $target = $app.FullName
    }
    Remove-Item $log -ErrorAction SilentlyContinue
    $proc = Start-Process $azahar -ArgumentList "`"$target`"" -WindowStyle Hidden -PassThru
    $start = Get-Date
    while (((Get-Date) - $start).TotalSeconds -lt $Seconds -and -not $proc.HasExited) {
        [void][AzWin]::HideAll($proc.Id)      # Qt may show its window after start-up; keep it hidden
        Start-Sleep -Milliseconds 500
        if ($Until -and (Test-Path $log) -and (Select-String -Path $log -Pattern $Until -SimpleMatch -Quiet)) { break }
    }
    "Ran for $([int]((Get-Date) - $start).TotalSeconds) s."
    Get-Process azahar -ErrorAction SilentlyContinue | Stop-Process -Force
}
finally {
    Start-Sleep -Milliseconds 500
    [IO.File]::WriteAllBytes($config, $backup)
    Remove-Item $saved -ErrorAction SilentlyContinue
}
if (Test-Path $log) { Get-Content $log -Tail $Tail } else { "No runtime log: see $env:APPDATA\Azahar\log\azahar_log.txt" }
