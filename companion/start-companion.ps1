<#
.SYNOPSIS
  Starts the HomeWatch companion hidden, so that it keeps running after the
  program that started it closes.
.DESCRIPTION
  Programs such as the Claude desktop app run their commands inside a Windows
  "job", and everything started in that job is ended when the app closes or
  restarts. A companion started from there with a plain Start-Process died with
  the app, silently, and the board then showed no PC until the next login.
  The Claude app also keeps registry and AppData changes made from inside it
  private to itself.

  So this starts it through WMI first: WMI's processes belong to no app, so the
  companion runs exactly as it does when Windows starts it at login (same
  session, same view of the registry and files). If WMI fails, it starts it
  outside the caller's job (CREATE_BREAKAWAY_FROM_JOB), and only as a last
  resort with Start-Process. The companion lives in %USERPROFILE%\.homewatch,
  not AppData: copies started outside the app couldn't find a script installed
  in AppData from inside it (that's why WMI's copies used to "end at once").

  If a companion is already running, this says so and starts nothing.
.PARAMETER Script
  The companion to start. Default: the installed copy in %USERPROFILE%\.homewatch.
.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File companion\start-companion.ps1
#>
param([string]$Script = (Join-Path $env:USERPROFILE '.homewatch\homewatch-companion.ps1'))

if (-not (Test-Path -LiteralPath $Script)) { Write-Error "No companion at $Script (run install-companion.ps1 first)."; exit 1 }
$running = @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe' OR Name='pwsh.exe'" -ErrorAction SilentlyContinue |
    Where-Object { [string]$_.CommandLine -like '*homewatch-companion.ps1*' -and [string]$_.CommandLine -notlike '*-DryRun*' })
if ($running.Count) { Write-Output "The HomeWatch companion is already running (pid $($running[0].ProcessId))."; exit 0 }

$ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
# The same command line as the login entry (install-companion.ps1).
$cmd = "`"$ps`" -WindowStyle Hidden -NoProfile -ExecutionPolicy Bypass -File `"$Script`""
$dir = Split-Path -Parent $Script
$why = ''

try {
  # No CurrentDirectory: the companion only uses full paths.
  $r = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -ErrorAction Stop -Arguments @{
    CommandLine = $cmd
    ProcessStartupInformation = New-CimInstance -ClassName Win32_ProcessStartup -ClientOnly -Property @{ ShowWindow = [uint16]0 }
  }
  if ($r.ReturnValue -eq 0) {
    # Only trust it if it's still there a few seconds later.
    Start-Sleep -Seconds 4
    if (Get-Process -Id $r.ProcessId -ErrorAction SilentlyContinue) { Write-Output "Started the HomeWatch companion (pid $($r.ProcessId))."; exit 0 }
    $why = "WMI's copy ended at once"
  } else { $why = "WMI returned $($r.ReturnValue)" }
} catch { $why = "WMI: $($_.Exception.Message)" }

if (-not ('HwSpawn' -as [type])) {
  Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class HwSpawn {
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
  struct STARTUPINFO {
    public int cb; public string lpReserved, lpDesktop, lpTitle;
    public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
    public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
  }
  [StructLayout(LayoutKind.Sequential)]
  struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
  [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
  static extern bool CreateProcess(string app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit,
                                   int flags, IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  // Hidden console, no inherited handles, outside the caller's job. Returns the pid, or minus the Windows error.
  public static int StartBreakaway(string cmd, string dir) {
    var si = new STARTUPINFO(); si.cb = Marshal.SizeOf(typeof(STARTUPINFO));
    si.dwFlags = 1; si.wShowWindow = 0;                    // STARTF_USESHOWWINDOW, SW_HIDE
    const int CREATE_NEW_CONSOLE = 0x10, CREATE_BREAKAWAY_FROM_JOB = 0x01000000;
    PROCESS_INFORMATION pi;
    if (!CreateProcess(null, new StringBuilder(cmd), IntPtr.Zero, IntPtr.Zero, false,
                       CREATE_NEW_CONSOLE | CREATE_BREAKAWAY_FROM_JOB, IntPtr.Zero, dir, ref si, out pi))
      return -Marshal.GetLastWin32Error();
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return pi.dwProcessId;
  }
}
'@
}

$id = [HwSpawn]::StartBreakaway($cmd, $dir)
if ($id -gt 0) { Write-Output "Started the HomeWatch companion outside this app's job (pid $id; $why)."; exit 0 }
$why += ", Windows error $(-$id)"

Start-Process $ps -WindowStyle Hidden -ArgumentList '-WindowStyle', 'Hidden', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$Script`""
Write-Output "Started the HomeWatch companion ($why); it may stop when the program that started it closes."
