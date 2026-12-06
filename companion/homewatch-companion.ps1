<#
.SYNOPSIS
  HomeWatch companion: sends this PC's live stats and Claude Code activity to a
  HomeWatch board (LilyGO T-Display-S3) over USB serial.

.DESCRIPTION
  Normally started hidden at login by the Startup shortcut that install-companion.ps1
  creates. It:
   - finds the board by its USB ID (VID 303A, PID 1001) and opens its COM port at
     115200 baud with DTR and RTS off, so opening the port doesn't reset the board;
   - sends "@time {ms, tz}" (the PC's clock and time zone) on connect and every
     10 minutes, so the board's clock is right without WiFi;
   - sends "@hello {...}" on connect, then replays the last few Claude events of
     each session active in the last hour (so a restarted board lists them all);
   - sends "@sys {...}" once a second: CPU (and its speed), RAM, GPU, network,
     disk, battery, uptime, the case temperature and whether heat is slowing
     the CPU (Windows' thermal zones), and the 3 busiest processes;
   - sends "@procs {...}" every 3 s, twice: the PC's programs grouped by name with
     their CPU % and private memory, the 8 busiest and the 8 biggest (the PC
     page's process list);
   - sends "@claude {...}" for each line the Claude Code hook appends to
     %USERPROFILE%\.homewatch\claude-events.jsonl;
   - sends "@ctitle {sid, title}" with each running session's title (what the
     Claude app's sidebar shows), read from %USERPROFILE%\.claude\sessions\*.json,
     when it first sees it, when it changes, and again on every connect;
   - sends "@net {...}" (this PC's network: WiFi security, router, DNS, alerts)
     every 30 s and "@pcsec {...}" (firewall, antivirus, updates, UAC, ports)
     every 5 minutes, from checks that run in the background, plus PC
     security's extra findings ("pcx": Windows hardening, saved WiFi, IPv6
     router, new devices) when they change;
   - on a network confirmed as yours, watches for new devices without sending
     anything: the PC's neighbour tables and the mDNS/SSDP announcements
     devices multicast anyway (UDP 5353/1900, receive only);
   - shares its recent Claude sessions with your other PCs' companions (UDP
     47811, home network / WireGuard peers only) and passes theirs to the board;
   - runs a LAN scan when the board asks for one ("@req lanscan", only on a
     network confirmed as yours) and sends the devices as "@lan {...}" lines;
     likewise the router-openings, open-ports and guest-network scans ("@req
     upnp" / "ports" / "guest") and the gate for the board's own fake-hotspot
     test ("@req karma"); and the HTTPS, DNS, internet-exposure and VPN checks
     ("@req tls" / "dns" / "expose" / "vpn", fine on any network), sending
     findings as "@find {...}" lines;
   - checks the internet every 5 s (a ping to 1.1.1.1 and 8.8.8.8; on a network
     confirmed as yours also the router, to tell your WiFi from your provider)
     and sends "@inet {...}"; outages go to the board's Security log;
   - watches this PC for things that sneak on: devices that can type (BadUSB),
     new network adapters, startup programs, scheduled tasks, services,
     administrators, user accounts and trusted root certificates;
   - sends "@event {...}" for the board's Security log (new devices, router or
     DNS changes, outages, what appeared on this PC), and the last week's again
     on connect, so what happened while the board was unplugged still reaches it;
   - brings a Claude session's window to the front when the board asks
     ("@req focus {sid}");
   - appends everything the board prints to %USERPROFILE%\.homewatch\board.log.
  Its own problems (never stats) go to %USERPROFILE%\.homewatch\companion.log.

  Only one copy runs at a time. To make it let go of the port, create the file
  %USERPROFILE%\.homewatch\stop-request: it deletes the file and exits within a second.

.PARAMETER DryRun
  Print the lines it would send to stdout instead of opening a serial port.
.PARAMETER Seconds
  Exit after this many seconds (0, the default, runs until stopped).

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\homewatch-companion.ps1 -DryRun -Seconds 10
#>
[CmdletBinding()]
param(
  [switch]$DryRun,
  [int]$Seconds = 0,
  [switch]$Restarted   # started by the daily self-restart: wait for the old copy to finish
)

Set-StrictMode -Off
$ErrorActionPreference = 'Continue'
$ProgressPreference = 'SilentlyContinue'

# ------------------------------------------------------------------ constants
$ProtocolVersion = 1
$MaxLineBytes    = 480                       # per line, "\n" included
$ReplaySessions  = 6                         # sessions replayed on connect (the board tracks 6)
$ReplayPerSid    = 6                         # their last events (the board keeps 6 recent steps each)
$ReplayMaxAgeMs  = 3600000                   # only sessions active in the last hour
$BoardUsbPrefix  = 'USB\VID_303A&PID_1001'
$NvMarker        = 'utilization.gpu,memory.used,memory.total,temperature.gpu,name'
$NvArgs          = "--query-gpu=$NvMarker --format=csv,noheader,nounits --id=0 -l 2"

$Inv          = [Globalization.CultureInfo]::InvariantCulture
$Utf8         = New-Object Text.UTF8Encoding $false
$DataDir      = Join-Path $env:USERPROFILE '.homewatch'   # not AppData: the Claude app keeps AppData changes made from inside it private
$EventsPath   = Join-Path $DataDir 'claude-events.jsonl'
$StopPath     = Join-Path $DataDir 'stop-request'
$LogPath      = Join-Path $DataDir 'companion.log'
$BoardLogPath = Join-Path $DataDir 'board.log'
$PcLogPath    = Join-Path $DataDir 'pc-version.log'   # what the PC version (homewatch-pc.exe) prints, when it's the one connected
$SessionsDir  = Join-Path $env:USERPROFILE '.claude\sessions'   # Claude Code: one <pid>.json per running session
$PeersPath    = Join-Path $DataDir 'peers.txt'                  # your other PCs over WireGuard, one address per line
$PeerPort     = 47811                                           # UDP, companion to companion
$PeerRuleName = 'HomeWatch: Claude sessions from your other PCs'  # the firewall rule allow-peers.ps1 adds
$ThermalOkPath = Join-Path $DataDir 'thermal-zone-moves'         # exists once this PC's case sensor proved real
$SecEventsPath = Join-Path $DataDir 'security-events.json'       # the last 60 events for the board's Security log
$PcWatchPath   = Join-Path $DataDir 'pcwatch.json'               # what's known on this PC, and what's new
try { $null = [IO.Directory]::CreateDirectory($DataDir) } catch {}

$Clock   = [Diagnostics.Stopwatch]::StartNew()
$LogSeen = @{}
$Sessions = @{}  # session id -> @{ busy = its turn's "busy" event; recent = its last events; last = newest t }
$Due     = @{ sys = 0L; search = 0L; gpu = 0L; top = 0L; bat = 0L; nets = 0L; titles = 0L; time = 0L; therm = 0L }
$Titles  = @{}   # session id (first 6 characters) -> title
$TitleFileSeen = @{}   # status file path -> last write time we already read
$S = @{                                                      # all mutable state
  port = $null; portName = $null; link = $null; pcPipe = $null; portKey = $null; boardPort = $null; boardSince = 0L; nextWmi = 0L; huntUntil = 0L; primed = $false; boardBuf = ''; busyPort = $null
  evOffset = 0L
  cpuPc = $null; cpuProc = $null; diskPc = $null; ci = $null
  gpuEngCat = $null; gpuMemCat = $null; gpuPrev = $null; gpu = $null; vramUsed = $null; vramTotal = $null; gname = $null
  nvPath = $null; nvProc = $null; nvTask = $null; nv = $null; nvFails = 0; nvRestartAt = 0L
  nics = $null; netPrev = $null; netPrevAt = 0L
  topPrev = $null; topPrevAt = 0L; topPrevWall = [DateTime]::Now; top = $null; procs = $null; procsDue = $false
  bat = $null; boot = $null
  locked = $false; pcwSeq = 0
}
$Stdout = $null
if ($DryRun) { $Stdout = [Console]::OpenStandardOutput() }

function Get-Ms { $Clock.ElapsedMilliseconds }
function Get-UnixMs { [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() }

# ------------------------------------------------------------------ logging
function Add-CappedText([string]$Path, [string]$Text, [long]$Cap) {
  # Append text; once the file is over $Cap bytes it becomes <name>.1 and a new file starts.
  try {
    $fi = New-Object IO.FileInfo $Path
    if ($fi.Exists -and $fi.Length -gt $Cap) {
      $old = "$Path.1"
      if ([IO.File]::Exists($old)) { [IO.File]::Delete($old) }
      [IO.File]::Move($Path, $old)
    }
    [IO.File]::AppendAllText($Path, $Text, $Utf8)
  } catch {}
}

function Write-HwLog([string]$Message, [string]$Key, [switch]$Always) {
  # The same problem is written at most once every 10 minutes, so days of an
  # unplugged board or a missing counter don't fill the disk.
  if (-not $Always) {
    if (-not $Key) { $Key = $Message }
    $now = Get-Ms
    $last = $LogSeen[$Key]
    if ($null -ne $last -and $now - $last -lt 600000) { return }
    if ($LogSeen.Count -gt 200) { $LogSeen.Clear() }
    $LogSeen[$Key] = $now
  }
  $stamp = [DateTime]::Now.ToString('yyyy-MM-dd HH:mm:ss', $Inv)
  Add-CappedText $LogPath "$stamp [$PID] $Message`r`n" 262144
  if ($DryRun) { try { [Console]::Error.WriteLine("companion: $Message") } catch {} }
}

# ------------------------------------------------------------------ JSON
function Limit-Text($s, [int]$Max) {
  if ($null -eq $s) { return '' }
  $s = (([string]$s) -replace '[\x00-\x1f\x7f]', ' ').Trim()
  if ($s.Length -gt $Max) {
    $s = $s.Substring(0, $Max)
    if ([char]::IsHighSurrogate($s[$s.Length - 1])) { $s = $s.Substring(0, $s.Length - 1) }
    $s = $s.TrimEnd()
  }
  $s
}

function Get-JsonText([string]$s) {
  # The inside of a JSON string, for text that already went through Limit-Text.
  $s.Replace('\', '\\').Replace('"', '\"')
}

function ConvertTo-HwJson($v) {
  # Compact JSON with invariant numbers (a German PC would otherwise write 12,5).
  if ($null -eq $v) { return 'null' }
  if ($v -is [string]) { return '"' + ($v -replace '[\x00-\x1f]', ' ').Replace('\', '\\').Replace('"', '\"') + '"' }
  if ($v -is [bool]) { if ($v) { return 'true' } else { return 'false' } }
  if ($v -is [int] -or $v -is [long]) { return $v.ToString($Inv) }
  if ($v -is [double] -or $v -is [single] -or $v -is [decimal]) {
    $d = [double]$v
    if ([double]::IsNaN($d) -or [double]::IsInfinity($d)) { return 'null' }
    $d = [Math]::Round($d, 1)
    if ($d -eq 0) { return '0' }
    return $d.ToString('0.#', $Inv)
  }
  if ($v -is [Collections.IDictionary]) {
    $parts = foreach ($k in $v.Keys) { (ConvertTo-HwJson ([string]$k)) + ':' + (ConvertTo-HwJson $v[$k]) }
    return '{' + ($parts -join ',') + '}'
  }
  if ($v -is [Collections.IEnumerable]) {
    $parts = foreach ($x in $v) { ConvertTo-HwJson $x }
    return '[' + ($parts -join ',') + ']'
  }
  return ConvertTo-HwJson ([string]$v)
}

# ------------------------------------------------------------------ sending
function Send-HwLine([string]$Line) {
  if (-not $Line) { return }
  $bytes = $Utf8.GetBytes($Line + "`n")
  if ($bytes.Length -gt $MaxLineBytes) {
    Write-HwLog "Dropped a $($bytes.Length)-byte line starting '$($Line.Substring(0, [Math]::Min(12, $Line.Length)))'." -Key 'longline'
    return
  }
  if ($DryRun) {
    try { $Stdout.Write($bytes, 0, $bytes.Length); $Stdout.Flush() } catch {}
    return
  }
  # $script:S, not $S: a caller's local $s (names ignore case) would hide it.
  $port = $script:S.port
  if (-not $port) { return }
  try { $port.Write($bytes, 0, $bytes.Length) }
  catch { Close-Board "write failed: $($_.Exception.Message)" }
}

function Format-ClaudeLine($e, [long]$NowMs) {
  $ago = $NowMs - [long]$e.t
  if ($ago -lt 0) { $ago = 0L }
  $whatMax = 40; $dirMax = 24
  for ($try = 0; $try -lt 4; $try++) {
    $o = [ordered]@{
      ago  = [long]$ago
      ev   = Limit-Text $e.ev 8
      sid  = Limit-Text $e.sid 6
      dir  = Limit-Text $e.dir $dirMax
      tool = Limit-Text $e.tool 16
      what = Limit-Text $e.what $whatMax
    }
    if ($e.pc) { $o.pc = Limit-Text $e.pc 15 }   # a session on another PC
    $line = '@claude ' + (ConvertTo-HwJson $o)
    if ($Utf8.GetByteCount($line) -lt $MaxLineBytes) { return $line }
    $whatMax = [int][Math]::Floor($whatMax / 2); $dirMax = [int][Math]::Floor($dirMax / 2)   # only with exotic characters
  }
  $line
}

function Format-TitleLine([string]$Sid, [string]$Title) {
  '@ctitle ' + (ConvertTo-HwJson ([ordered]@{ sid = $Sid; title = $Title }))
}

function Send-TimeLine {
  # The board has no clock battery: it takes the PC's time (UTC) and time zone.
  $tz = [int][TimeZoneInfo]::Local.GetUtcOffset([DateTime]::Now).TotalMinutes
  Send-HwLine ('@time ' + (ConvertTo-HwJson ([ordered]@{ ms = (Get-UnixMs); tz = $tz })))
  $Due.time = (Get-Ms) + 600000
}

function Send-Hello {
  Send-HwLine ('@hello ' + (ConvertTo-HwJson ([ordered]@{ host = $S.host; os = $S.os; ver = [int]$ProtocolVersion })))
  Send-TimeLine
  # Each recent session's last steps (plus the start of its current turn), so a
  # board that just restarted lists quiet sessions too, not only busy ones.
  $nowMs = Get-UnixMs
  $recent = @($Sessions.GetEnumerator() | Where-Object { $nowMs - $_.Value.last -lt $ReplayMaxAgeMs } |
      Sort-Object { $_.Value.last } -Descending | Select-Object -First $ReplaySessions)
  foreach ($kv in $recent) {
    $evs = New-Object 'Collections.Generic.List[object]'
    $b = $kv.Value.busy
    if ($b -and -not $kv.Value.recent.Contains($b)) { $evs.Add($b) }
    $evs.AddRange($kv.Value.recent)
    foreach ($e in $evs) { Send-HwLine (Format-ClaudeLine $e $nowMs) }
  }
  foreach ($k in @($Titles.Keys)) { Send-HwLine (Format-TitleLine $k $Titles[$k]) }
  Send-SecEvents   # the last week's, so what happened while the board was unplugged reaches it
  # Sessions on your other PCs heard in the last hour.
  foreach ($kv in @($PeerSessions.GetEnumerator() | Where-Object { (Get-Ms) - $_.Value.heard -lt $ReplayMaxAgeMs })) {
    foreach ($e in $kv.Value.events) { Send-HwLine (Format-ClaudeLine $e $nowMs) }
    if ($kv.Value.title) { Send-HwLine (Format-TitleLine $kv.Key $kv.Value.title) }
  }
  Send-NetLines -Force
  Send-InetLine
  if ($S.health) { Send-Findings 'health' $S.health 0 -Quiet }
  if ($S.conns) { Send-Findings 'conns' $S.conns 0 -Quiet }
  Send-DataLine
  $Usage.scanAt = 0L   # usage counts on the next loop
}

function Add-SessionEvent($e) {
  $sid = [string]$e.sid
  if (-not $sid) { return }
  $s = $Sessions[$sid]
  if (-not $s) {
    if ($Sessions.Count -ge 50) {   # forget sessions quiet for over two hours
      $old = (Get-UnixMs) - 7200000
      foreach ($k in @($Sessions.Keys)) { if ($Sessions[$k].last -lt $old) { $Sessions.Remove($k) } }
    }
    $s = @{ busy = $null; recent = (New-Object 'Collections.Generic.List[object]'); last = 0L }
    $Sessions[$sid] = $s
  }
  if ($e.ev -eq 'busy') { $s.busy = $e }
  $s.recent.Add($e)
  while ($s.recent.Count -gt $ReplayPerSid) { $s.recent.RemoveAt(0) }
  if ([long]$e.t -gt $s.last) { $s.last = [long]$e.t }
}

# ------------------------------------------------------------------ Claude session titles
function Update-Titles {
  # Each running Claude Code session keeps %USERPROFILE%\.claude\sessions\<pid>.json
  # with its id and title ("name", what the Claude app's sidebar shows). Only
  # files that changed since the last look are read; the *.key files are never touched.
  try {
    if (-not [IO.Directory]::Exists($SessionsDir)) { return }
    if ($TitleFileSeen.Count -gt 200) { $TitleFileSeen.Clear() }
    if ($Titles.Count -gt 200) { $Titles.Clear() }
    foreach ($f in [IO.Directory]::GetFiles($SessionsDir, '*.json')) {
      $t = [IO.File]::GetLastWriteTimeUtc($f).Ticks
      if ($TitleFileSeen[$f] -eq $t) { continue }
      $j = $null
      try { $j = ConvertFrom-Json ([IO.File]::ReadAllText($f, $Utf8)) } catch { continue }   # mid-write: next time
      $TitleFileSeen[$f] = $t
      if ($null -eq $j) { continue }
      $sid = Limit-Text $j.sessionId 6
      $title = Limit-Text $j.name 48
      if (-not $sid -or -not $title -or $Titles[$sid] -ceq $title) { continue }
      $Titles[$sid] = $title
      Send-HwLine (Format-TitleLine $sid $title)
    }
  } catch { Write-HwLog "Reading Claude session titles: $($_.Exception.Message)" -Key 'titles' }
}

# ------------------------------------------------------------------ Claude events (tail of the hook's file)
function Read-NewEvents([switch]$Initial) {
  try {
    $fi = New-Object IO.FileInfo $EventsPath
    if (-not $fi.Exists) { $S.evOffset = 0L; return }
    $len = $fi.Length
    if ($len -lt $S.evOffset) { $S.evOffset = 0L }       # the hook emptied the file: start over
    if ($len -eq $S.evOffset) { return }
    $start = $S.evOffset   # at start-up: the whole file (the hook keeps it under 256 KB)
    $count = [int][Math]::Min($len - $start, 1048576)
    $buf = New-Object byte[] $count
    $got = 0
    $fs = New-Object IO.FileStream($EventsPath, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
    try {
      $null = $fs.Seek($start, [IO.SeekOrigin]::Begin)
      while ($got -lt $count) { $n = $fs.Read($buf, $got, $count - $got); if ($n -le 0) { break }; $got += $n }
    } finally { $fs.Dispose() }
    if ($got -le 0) { return }
    $lastNl = [Array]::LastIndexOf($buf, [byte]10, $got - 1)
    if ($lastNl -lt 0) {                                  # no complete line yet (or an absurd one)
      if ($got -ge 1048576) { $S.evOffset = $start + $got }
      return
    }
    $S.evOffset = $start + $lastNl + 1
    $lines = $Utf8.GetString($buf, 0, $lastNl).Split([char]10)
    $nowMs = Get-UnixMs
    $tooOld = $nowMs - $ReplayMaxAgeMs
    for ($i = 0; $i -lt $lines.Length; $i++) {
      $l = $lines[$i].Trim()
      if (-not $l) { continue }
      # At start-up only the last hour matters: skip older lines before the (slow) JSON parse.
      if ($Initial -and $l -match '^\{"t":(\d+)' -and [long]$Matches[1] -lt $tooOld) { continue }
      try { $e = ConvertFrom-Json $l } catch { Write-HwLog 'Skipped a malformed line in claude-events.jsonl.' -Key 'badline'; continue }
      if ($null -eq $e -or $null -eq $e.t -or -not $e.ev) { continue }
      Add-SessionEvent $e
      if ($e.sid -and -not $Titles.ContainsKey([string]$e.sid)) { $Due.titles = 0L }   # new session: look up its title now
      if (-not $Initial) { Send-HwLine (Format-ClaudeLine $e $nowMs) }
    }
  } catch { Write-HwLog "Reading claude-events.jsonl: $($_.Exception.Message)" -Key 'events' }
}

# ------------------------------------------------------------------ the PC version's link
# The PC version of the firmware (pc\, homewatch-pc.exe) connects to this local
# pipe instead of a USB port. HwPipeLink offers the few SerialPort members the
# board code uses (Write, BytesToRead, ReadExisting, DiscardOutBuffer, BaseStream,
# Dispose), so the rest of the companion treats it as a board. Only this PC
# (this Windows user) can connect: other users and the network are refused.
$PcPipeName = 'homewatch-pc'
$HwPipeOk = $false
try {
  Add-Type -ErrorAction Stop -TypeDefinition @'
using System; using System.IO; using System.IO.Pipes; using System.Text; using System.Threading;
using System.Security.AccessControl; using System.Security.Principal;
public sealed class HwPipeLink : IDisposable {
  readonly NamedPipeServerStream pipe;
  readonly object gate = new object();
  readonly MemoryStream inbuf = new MemoryStream();
  readonly Decoder utf8 = new UTF8Encoding(false).GetDecoder();
  volatile bool connected, closed;
  public HwPipeLink(string name) {
    var ps = new PipeSecurity();
    ps.AddAccessRule(new PipeAccessRule(WindowsIdentity.GetCurrent().User, PipeAccessRights.ReadWrite, AccessControlType.Allow));
    ps.AddAccessRule(new PipeAccessRule(new SecurityIdentifier(WellKnownSidType.NetworkSid, null), PipeAccessRights.FullControl, AccessControlType.Deny));
    pipe = new NamedPipeServerStream(name, PipeDirection.InOut, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous, 65536, 65536, ps);
    pipe.BeginWaitForConnection(OnConnect, null);
  }
  void OnConnect(IAsyncResult ar) {
    try { pipe.EndWaitForConnection(ar); } catch { closed = true; return; }
    connected = true;
    var t = new Thread(ReadLoop); t.IsBackground = true; t.Start();
  }
  void ReadLoop() {
    var b = new byte[8192];
    // Over 4 MB unread means the companion's loop has stalled: drop the link
    // (the PC version reconnects) rather than grow without limit.
    try {
      int n;
      while ((n = pipe.Read(b, 0, b.Length)) > 0) {
        lock (gate) { if (inbuf.Length > 4 * 1024 * 1024) break; inbuf.Write(b, 0, n); }
      }
    } catch { }
    closed = true;
  }
  public bool IsConnected { get { return connected && !closed; } }
  public bool IsClosed { get { return closed; } }
  public int BytesToRead { get { lock (gate) return (int)inbuf.Length; } }  // the companion checks IsClosed itself
  public string ReadExisting() {
    byte[] d;
    lock (gate) { d = inbuf.ToArray(); inbuf.SetLength(0); }
    var c = new char[utf8.GetCharCount(d, 0, d.Length, false)];
    utf8.GetChars(d, 0, d.Length, c, 0, false);
    return new string(c);
  }
  public void Write(byte[] b, int off, int n) {
    if (!IsConnected) throw new IOException("the PC version isn't connected");
    // At most 1 s: a PC version that stops reading must never freeze the companion's loop.
    bool done;
    try { done = pipe.WriteAsync(b, off, n).Wait(1000); }
    catch (Exception e) { closed = true; throw new IOException("the PC version's link failed: " + e.Message); }
    if (!done) { closed = true; throw new IOException("the PC version stopped reading for 1 s"); }
  }
  public void DiscardOutBuffer() { }
  public Stream BaseStream { get { return pipe; } }
  public void Dispose() { closed = true; try { pipe.Dispose(); } catch { } }
}
'@
  $HwPipeOk = $true
} catch { Write-HwLog "The PC version's link is unavailable: $($_.Exception.Message)" -Key 'pipe' }

# Called while no board is connected: keeps one pipe waiting, and takes the PC
# version as "the board" once it connects. A real board found first wins.
function Connect-PcVersion {
  if (-not $HwPipeOk -or $DryRun) { return }
  $p = $S.pcPipe
  if ($p -and $p.IsClosed) { try { $p.Dispose() } catch {}; $p = $null; $S.pcPipe = $null }
  if (-not $p) {
    try { $S.pcPipe = New-Object HwPipeLink $PcPipeName }
    catch { Write-HwLog "Can't open the PC version's pipe: $($_.Exception.Message)" -Key 'pipe-open'; return }
    return
  }
  if (-not $p.IsConnected) { return }
  $S.pcPipe = $null
  $S.port = $p; $S.portName = 'the PC version'; $S.link = 'pc'; $S.boardBuf = ''
  Write-HwLog 'Connected to the PC version (homewatch-pc.exe) over its local pipe.' -Always
  Send-Hello
  $Due.sys = 0L
}

# ------------------------------------------------------------------ the board's serial port
function Find-BoardPort {
  # Listing port names is cheap; the WMI lookup (~0.1-0.4 s) only runs when that list changes,
  # for 10 s after Windows reports a device plugged in (huntUntil), or once a minute.
  # The list alone isn't enough: Windows can keep listing COM3 while the board is unplugged,
  # so a replugged board changed nothing and waited up to a minute.
  $names = @([IO.Ports.SerialPort]::GetPortNames() | Sort-Object -Unique)
  $key = $names -join ','
  if ($key -ne $S.portKey -or (Get-Ms) -ge $S.nextWmi -or (Get-Ms) -lt $S.huntUntil) {
    if ($key -ne $S.portKey) { $S.busyPort = $null }   # the ports changed: a busy board may be free now
    $S.portKey = $key
    $S.nextWmi = (Get-Ms) + 60000
    $prev = $S.boardPort
    $S.boardPort = $null
    if ($names.Count -gt 0) {
      try {
        foreach ($d in @(Get-CimInstance Win32_PnPEntity -Filter "PNPDeviceID LIKE 'USB\\VID[_]303A%'" -ErrorAction Stop)) {
          $id = [string]$d.PNPDeviceID
          if ($id.StartsWith($BoardUsbPrefix, [StringComparison]::OrdinalIgnoreCase) -and [string]$d.Name -match '\((COM\d+)\)') {
            if ($names -contains $Matches[1]) { $S.boardPort = $Matches[1]; break }
          }
        }
      } catch { Write-HwLog "Looking for the board: $($_.Exception.Message)" -Key 'wmi' }
    }
    if ($S.boardPort -and $S.boardPort -ne $prev) { $S.boardSince = Get-Ms; $S.primed = $false }   # newly found: prime it first (Connect-Board)
    if ($S.boardPort) { $S.huntUntil = 0L }
  }
  $S.boardPort
}

function Connect-Board {
  $name = Find-BoardPort
  if (-not $name) { return }
  if (-not $S.primed) {
    # The ESP32-S3 resets when a PC first opens its port after it is plugged in: its
    # USB serial port does that in hardware (Windows' default line state at that first
    # open reads as "reset") and can't be told not to. Take that reset now, with a
    # quick open and close that sends nothing, while the board still keeps its screen
    # dark after power-on (firmware: waitForFirstOpen), so it starts once, visibly,
    # instead of starting, going dark and starting again when we connect.
    $S.primed = $true
    $p0 = $null
    try {
      $p0 = New-Object IO.Ports.SerialPort($name, 115200)
      $p0.DtrEnable = $false; $p0.RtsEnable = $false; $p0.Handshake = [IO.Ports.Handshake]::None
      $p0.Open()
      try { [GC]::SuppressFinalize($p0.BaseStream) } catch {}
      try { $p0.BaseStream.Dispose() } catch {}
    } catch {} finally { if ($p0) { try { $p0.Dispose() } catch {} } }
    $S.boardSince = Get-Ms              # it may be restarting now: give it its boot time from here
    return
  }
  # A board that just appeared may still be booting. Anything we send before its
  # firmware is up lands in the USB receive FIFO unread (core 2.0.14), and older
  # firmware then refuses all input until the next proper reset. Give it time.
  if ((Get-Ms) - $S.boardSince -lt 2500) { return }
  $sp = $null
  try {
    $sp = New-Object IO.Ports.SerialPort($name, 115200)
    $sp.DtrEnable = $false            # DTR/RTS changes can reset the ESP32-S3
    $sp.RtsEnable = $false
    $sp.Handshake = [IO.Ports.Handshake]::None
    $sp.Encoding = $Utf8
    $sp.ReadTimeout = 500
    $sp.WriteTimeout = 1000
    $sp.ReadBufferSize = 65536        # room for a burst of board logs between our 250 ms polls
    $sp.Open()
    # .NET can throw from this stream's finalizer after a USB unplug and kill the
    # process; we always close it ourselves, so skip the finalizer.
    try { [GC]::SuppressFinalize($sp.BaseStream) } catch {}
  } catch {
    if ($sp) { try { $sp.Dispose() } catch {} }
    Write-HwLog "Board found on $name but the port can't be opened (in use?): $($_.Exception.Message)" -Key "open-$name"
    $S.busyPort = $name   # held by something else: it doesn't push the PC version off (until it opens or the ports change)
    return
  }
  $S.busyPort = $null
  $S.port = $sp; $S.portName = $name; $S.link = 'board'; $S.boardBuf = ''
  Write-HwLog "Connected to the board on $name." -Always
  Send-Hello
  $Due.sys = 0L
}

function Close-Board([string]$Why) {
  $sp = $S.port
  if (-not $sp) { return }
  $S.port = $null
  try { $sp.DiscardOutBuffer() } catch {}
  try { $sp.BaseStream.Dispose() } catch {}
  try { $sp.Dispose() } catch {}
  Write-HwLog "Disconnected from $($S.portName): $Why" -Always   # every time: a repeat hidden by the 10-minute rule looked like "never reconnected"
  $wasPc = $S.link -eq 'pc'
  $S.link = $null
  if ($wasPc) { $Due.search = (Get-Ms) + 1000; return }   # the board's own state is untouched: a board here isn't reset for it
  $S.portKey = $null                  # look the board up again
  $S.boardPort = $null                # so a board found again counts as new and gets its boot time
  $Due.search = (Get-Ms) + 3000
}

function Read-Board {
  # Whatever the board prints is its debug log: keep it in board.log (max 1 MB + one old file).
  $txt = $null
  try {
    if ($S.port.BytesToRead -le 0) { return }
    $txt = $S.port.ReadExisting()
  } catch { Close-Board "read failed: $($_.Exception.Message)"; return }
  if (-not $txt) { return }
  $S.boardBuf += $txt
  $out = New-Object Text.StringBuilder
  $stamp = [DateTime]::Now.ToString('yyyy-MM-dd HH:mm:ss.fff', $Inv)
  $requests = New-Object 'Collections.Generic.List[string]'
  $backups = New-Object 'Collections.Generic.List[string]'
  while (($i = $S.boardBuf.IndexOf("`n")) -ge 0) {
    $line = $S.boardBuf.Substring(0, $i).TrimEnd("`r")
    $S.boardBuf = $S.boardBuf.Substring($i + 1)
    if ($line.StartsWith('@bak')) {   # the board's backup: kept, not logged
      # Keep this guard: the PC version keeps its own flash on disk and says "fresh":1 in its
      # @bakhello, so without it the board's backup would be offered to (and restored into) it.
      if ($S.link -ne 'pc') { $backups.Add($line) }
      continue
    }
    $null = $out.Append($stamp).Append(' ').Append($line).Append("`r`n")
    if ($line.StartsWith('@req ')) { $requests.Add($line) }   # what the board asks for (see Invoke-BoardRequest)
  }
  foreach ($b in $backups) { Receive-Backup $b }
  foreach ($r in $requests) { Invoke-BoardRequest $r }
  if ($S.boardBuf.Length -gt 2000) { $null = $out.Append($stamp).Append(' ').Append($S.boardBuf).Append("`r`n"); $S.boardBuf = '' }
  if ($out.Length -gt 0) { Add-CappedText $(if ($S.link -eq 'pc') { $PcLogPath } else { $BoardLogPath }) $out.ToString() 1048576 }
}

# ------------------------------------------------------------------ stats
function New-HwCounter([string]$Category, [string]$Counter, [string]$Instance) {
  try {
    $pc = New-Object Diagnostics.PerformanceCounter($Category, $Counter, $Instance, $true)
    $null = $pc.NextValue()
    return $pc
  } catch {
    Write-HwLog "Counter \$Category($Instance)\$Counter is not available: $($_.Exception.Message)" -Always
    return $null
  }
}

function Get-ShortGpuName([string]$Name) {
  $n = (($Name -replace '\((R|TM|C)\)', '') -replace '\s+', ' ').Trim()
  if ($n.Length -gt 24) { $n = $n -replace '^NVIDIA ', '' }
  if ($n.Length -gt 24) { $n = $n -replace ' GPU$', '' }
  Limit-Text $n 24
}

function Get-GpuInfo {
  # The display adapter with the most dedicated memory (the discrete GPU if there is one).
  $best = $null
  try {
    foreach ($vc in @(Get-CimInstance Win32_VideoController -ErrorAction Stop)) {
      $name = [string]$vc.Name
      if (-not $name -or $name -match 'Microsoft Basic|Remote Display|Remote Desktop|Parsec|Citrix|Indirect Display') { continue }
      $bytes = 0.0
      try {
        $drv = (Get-ItemProperty -LiteralPath ('HKLM:\SYSTEM\CurrentControlSet\Enum\' + $vc.PNPDeviceID) -Name Driver -ErrorAction Stop).Driver
        $qw = (Get-ItemProperty -LiteralPath ('HKLM:\SYSTEM\CurrentControlSet\Control\Class\' + $drv) -Name 'HardwareInformation.qwMemorySize' -ErrorAction Stop).'HardwareInformation.qwMemorySize'
        if ($qw -is [byte[]]) { if ($qw.Length -ge 8) { $qw = [BitConverter]::ToUInt64($qw, 0) } else { $qw = 0 } }
        $bytes = [double]$qw
      } catch {}
      if (-not $best -or $bytes -gt $best.vram) { $best = @{ name = $name; vram = $bytes } }
    }
  } catch { Write-HwLog "GPU name: $($_.Exception.Message)" -Always }
  $best
}

function Find-NvSmi {
  $c = Get-Command nvidia-smi -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($c) { return $c.Source }
  $p = Join-Path $env:ProgramFiles 'NVIDIA Corporation\NVSMI\nvidia-smi.exe'
  if (Test-Path -LiteralPath $p) { return $p }
  $null
}

function Stop-OrphanNvSmi {
  # A companion that was killed (not stopped) leaves its "nvidia-smi -l 2" running; end those.
  try {
    foreach ($p in @(Get-CimInstance Win32_Process -Filter "Name='nvidia-smi.exe'" -ErrorAction Stop)) {
      if ([string]$p.CommandLine -notlike "*$NvMarker*") { continue }
      $parent = Get-Process -Id $p.ParentProcessId -ErrorAction SilentlyContinue
      if ($parent -and $parent.ProcessName -match '^(powershell|pwsh)$') { continue }
      Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
      Write-HwLog "Stopped a leftover nvidia-smi (pid $($p.ProcessId))." -Always
    }
  } catch {}
}

function Stop-NvSmi {
  if ($S.nvProc) {
    try { if (-not $S.nvProc.HasExited) { $S.nvProc.Kill() } } catch {}
    try { $S.nvProc.Dispose() } catch {}
  }
  $S.nvProc = $null; $S.nvTask = $null
}

function ConvertTo-NvNumber([string]$s) {
  $d = 0.0
  if ([double]::TryParse($s.Trim(), [Globalization.NumberStyles]::Float, $Inv, [ref]$d)) { return $d }
  $null
}

function Update-NvSmi {
  # nvidia-smi runs once in loop mode (-l 2) and we pick up its lines as they come:
  # much cheaper than starting it every 2 seconds.
  if (-not $S.nvPath) { return }
  $now = Get-Ms
  if (-not $S.nvProc) {
    if ($now -lt $S.nvRestartAt) { return }
    try {
      $psi = New-Object Diagnostics.ProcessStartInfo
      $psi.FileName = $S.nvPath
      $psi.Arguments = $NvArgs
      $psi.UseShellExecute = $false
      $psi.RedirectStandardOutput = $true
      $psi.CreateNoWindow = $true
      $S.nvProc = [Diagnostics.Process]::Start($psi)
      $S.nvTask = $S.nvProc.StandardOutput.ReadLineAsync()
    } catch {
      Stop-NvSmi
      $S.nvFails++; $S.nvRestartAt = $now + 60000
      Write-HwLog "nvidia-smi can't start: $($_.Exception.Message)" -Key 'nvstart'
    }
  } else {
    while ($S.nvTask -and $S.nvTask.IsCompleted) {
      $line = $null
      try { $line = $S.nvTask.Result } catch {}
      if ($null -eq $line) {
        Stop-NvSmi
        $S.nvFails++; $S.nvRestartAt = $now + 30000
        Write-HwLog 'nvidia-smi stopped; trying again in 30 s.' -Key 'nvexit'
        break
      }
      $p = $line.Split(',')
      if ($p.Length -ge 5) {
        $vu = ConvertTo-NvNumber $p[1]; $vt = ConvertTo-NvNumber $p[2]
        if ($null -ne $vu) { $vu = $vu / 1024 }
        if ($null -ne $vt) { $vt = $vt / 1024 }
        $S.nv = @{ at = $now; gpu = (ConvertTo-NvNumber $p[0]); vu = $vu; vt = $vt; temp = (ConvertTo-NvNumber $p[3])
                   nameJ = (Get-JsonText (Get-ShortGpuName (($p[4..($p.Length - 1)] -join ',').Trim()))) }
        $S.nvFails = 0
      }
      $S.nvTask = $S.nvProc.StandardOutput.ReadLineAsync()
    }
  }
  if ($S.nvFails -ge 10) {
    Stop-NvSmi; $S.nvPath = $null
    Write-HwLog 'Gave up on nvidia-smi; using Windows counters for the GPU.' -Always
  }
}

function Test-NvFresh { $S.nv -and ((Get-Ms) - $S.nv.at) -lt 6000 }

function Update-Gpu {
  # "GPU Engine" has one instance per process and engine (hundreds), so read the
  # whole category in one go instead of one PerformanceCounter per instance.
  if ($S.gpuEngCat) {
    try {
      $util = $S.gpuEngCat.ReadCategory()['Utilization Percentage']
      if ($null -eq $util) { throw "no 'Utilization Percentage' counter" }
      $prev = $S.gpuPrev
      $cur = @{}; $sums = @{}
      foreach ($inst in $util.Values) {
        $name = $inst.InstanceName
        $smp = $inst.Sample
        $cur[$name] = $smp
        if ($null -eq $prev) { continue }
        $old = $prev[$name]
        if ($null -eq $old -or $smp.RawValue -eq $old.RawValue) { continue }   # idle engine: skip the maths
        $v = [Diagnostics.CounterSample]::Calculate($old, $smp)
        if ($v -le 0) { continue }
        $i = $name.IndexOf('_engtype_')
        if ($i -lt 0) { continue }
        $type = $name.Substring($i + 9)
        if (-not $type) { continue }
        $j = $name.IndexOf('luid_'); $k = $name.IndexOf('_phys')
        if ($j -ge 0 -and $k -gt $j) { $type = $name.Substring($j, $k - $j) + '|' + $type }   # per adapter
        $sums[$type] = [double]$sums[$type] + $v
      }
      $S.gpuPrev = $cur
      if ($null -ne $prev) {
        $max = 0.0
        foreach ($v in $sums.Values) { if ($v -gt $max) { $max = $v } }
        $S.gpu = [Math]::Min(100.0, $max)            # the busiest engine type, like Task Manager
      }
    } catch { $S.gpu = $null; $S.gpuPrev = $null; Write-HwLog "GPU usage: $($_.Exception.Message)" -Key 'gpu' }
  }
  if ($S.gpuMemCat) {
    try {
      $max = -1.0
      foreach ($inst in $S.gpuMemCat.ReadCategory()['Dedicated Usage'].Values) { $r = [double]$inst.RawValue; if ($r -gt $max) { $max = $r } }
      if ($max -ge 0) { $S.vramUsed = $max / 1GB } else { $S.vramUsed = $null }
    } catch { $S.vramUsed = $null; Write-HwLog "GPU memory: $($_.Exception.Message)" -Key 'vram' }
  }
}

# One call to Windows for every process's name, CPU time and start time. .NET's
# Process.TotalProcessorTime / StartTime re-list all processes on each call, so with
# 400+ processes Update-Top took about 6 s and starved the board (it counts the link
# as lost after 4 s of silence). This takes about 20 ms.
$HwProcSnapOk = $false
try {
  Add-Type -ErrorAction Stop -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class HwProcSnap {
  [DllImport("ntdll.dll")] static extern int NtQuerySystemInformation(int cls, IntPtr buf, int len, out int ret);
  // Fills pid, name (without .exe, like Process.ProcessName), CPU ticks (kernel + user),
  // start time (FILETIME, UTC) and private working set in bytes (Task Manager's "Memory").
  // Returns the count, or -1 on failure.
  public static int Take(out int[] pid, out string[] name, out long[] cpu, out long[] start, out long[] mem) {
    pid = null; name = null; cpu = null; start = null; mem = null;
    int len = 1 << 20, ret, st; IntPtr b = Marshal.AllocHGlobal(len);
    try {
      for (int k = 0; (st = NtQuerySystemInformation(5, b, len, out ret)) == unchecked((int)0xC0000004) && k < 5; k++) {
        Marshal.FreeHGlobal(b); len = Math.Max(ret, len) + 65536; b = Marshal.AllocHGlobal(len);
      }
      if (st != 0) return -1;
      bool x64 = IntPtr.Size == 8;
      int nameLenOff = 56, nameBufOff = x64 ? 64 : 60, pidOff = x64 ? 80 : 68;
      var lp = new System.Collections.Generic.List<int>(); var ln = new System.Collections.Generic.List<string>();
      var lc = new System.Collections.Generic.List<long>(); var ls = new System.Collections.Generic.List<long>();
      var lm = new System.Collections.Generic.List<long>();
      int off = 0;
      while (true) {
        IntPtr e = IntPtr.Add(b, off);
        int id = (int)Marshal.ReadIntPtr(e, pidOff).ToInt64();
        int nl = Marshal.ReadInt16(e, nameLenOff) & 0xFFFF;
        IntPtr nb = Marshal.ReadIntPtr(e, nameBufOff);
        string nm = (nl > 0 && nb != IntPtr.Zero) ? Marshal.PtrToStringUni(nb, nl / 2) : "Idle";
        if (nm.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) nm = nm.Substring(0, nm.Length - 4);
        lp.Add(id); ln.Add(nm);
        lc.Add(Marshal.ReadInt64(e, 40) + Marshal.ReadInt64(e, 48));   // UserTime + KernelTime
        ls.Add(Marshal.ReadInt64(e, 32));                                 // CreateTime
        lm.Add(Marshal.ReadInt64(e, 8));                                  // WorkingSetPrivateSize
        int next = Marshal.ReadInt32(e, 0);
        if (next == 0) break;
        off += next;
      }
      pid = lp.ToArray(); name = ln.ToArray(); cpu = lc.ToArray(); start = ls.ToArray(); mem = lm.ToArray();
      return pid.Length;
    } finally { Marshal.FreeHGlobal(b); }
  }
}
'@
  $HwProcSnapOk = $true
} catch { Write-HwLog "Fast process list unavailable, using the slow one: $($_.Exception.Message)" -Key 'procsnap' }

function Update-Top {
  # CPU time per process name over the last ~3 s (all chrome.exe together, like Task Manager's groups).
  $now = Get-Ms
  $wall = [DateTime]::Now
  if ($HwProcSnapOk) {
    $pids = $null; $pnames = $null; $pcpu = $null; $pstart = $null; $pmem = $null
    $n = -1
    try { $n = [HwProcSnap]::Take([ref]$pids, [ref]$pnames, [ref]$pcpu, [ref]$pstart, [ref]$pmem) } catch {}
    if ($n -ge 0) {
      $prev = $S.topPrev
      $cur = @{}; $byName = @{}; $sum = 0L
      $memByName = @{}; $cntByName = @{}   # every process, for the PC page's process list
      $prevWallFt = 0L; if ($S.topPrevWall) { $prevWallFt = ([DateTime]$S.topPrevWall).ToFileTimeUtc() }
      for ($i = 0; $i -lt $n; $i++) {
        $id = $pids[$i]
        if ($id -eq 0) { continue }
        $nm0 = $pnames[$i]
        $memByName[$nm0] = [long]$memByName[$nm0] + $pmem[$i]
        $cntByName[$nm0] = [int]$cntByName[$nm0] + 1
        $t = $pcpu[$i]
        $cur[$id] = $t
        if ($null -ne $prev -and $t -gt 0) {
          $old = $prev[$id]
          $d = 0L
          if ($null -ne $old) { if ($t -gt $old) { $d = $t - $old } }
          elseif ($pstart[$i] -ge $prevWallFt) { $d = $t }   # born since the last look (compilers etc.)
          if ($d -gt 0) {
            $nm = $pnames[$i]
            $byName[$nm] = [long]$byName[$nm] + $d
            $sum += $d
          }
        }
      }
      $span = ($now - $S.topPrevAt) * 10000.0 * $S.cores
      $S.topPrev = $cur; $S.topPrevAt = $now; $S.topPrevWall = $wall
      if ($null -eq $prev -or $span -le 0) { return }
      $S.cpuProc = [Math]::Min(100.0, $sum * 100.0 / $span)
      $top = New-Object Collections.ArrayList
      foreach ($kv in ($byName.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 3)) {
        [void]$top.Add(@((Get-JsonText (Limit-Text $kv.Key 14)), ($kv.Value * 100.0 / $span)))
      }
      $S.top = $top
      # The process list (the PC page's last screen): programs grouped by name like Task
      # Manager, the 8 busiest and the 8 using the most memory.
      $rows = foreach ($kv in $memByName.GetEnumerator()) {
        [pscustomobject]@{ n = $kv.Key; c = [double]([long]$byName[$kv.Key] * 100.0 / $span); m = [long]$kv.Value; k = [int]$cntByName[$kv.Key] } }
      $S.procs = @{
        total = $n - 1   # without the Idle process
        cpu = @($rows | Sort-Object @{ Expression = 'c'; Descending = $true }, @{ Expression = 'm'; Descending = $true } | Select-Object -First 8)
        mem = @($rows | Sort-Object @{ Expression = 'm'; Descending = $true } | Select-Object -First 8)
      }
      $S.procsDue = $true
      return
    }
  }
  # Fallback: the original per-process .NET way (slow with many processes).
  try { $procs = [Diagnostics.Process]::GetProcesses() } catch { Write-HwLog "Process list: $($_.Exception.Message)" -Key 'procs'; return }
  $prev = $S.topPrev
  $cur = @{}; $byName = @{}; $sum = 0L
  foreach ($p in $procs) {
    try {
      $id = $p.Id
      if ($id -ne 0) {
        $t = $p.TotalProcessorTime.Ticks
        $cur[$id] = $t
        if ($null -ne $prev -and $t -gt 0) {
          $old = $prev[$id]
          $d = 0L
          if ($null -ne $old) { if ($t -gt $old) { $d = $t - $old } }
          elseif ($p.StartTime -ge $S.topPrevWall) { $d = $t }   # born since the last look (compilers etc.)
          if ($d -gt 0) {
            $nm = $p.ProcessName
            $byName[$nm] = [long]$byName[$nm] + $d
            $sum += $d
          }
        }
      }
    } catch {} finally { $p.Dispose() }
  }
  $span = ($now - $S.topPrevAt) * 10000.0 * $S.cores      # 100-ns ticks available on all cores
  $S.topPrev = $cur; $S.topPrevAt = $now; $S.topPrevWall = $wall
  if ($null -eq $prev -or $span -le 0) { return }
  $S.cpuProc = [Math]::Min(100.0, $sum * 100.0 / $span)   # only used if the CPU counter is missing
  $top = New-Object Collections.ArrayList
  foreach ($kv in ($byName.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 3)) {
    [void]$top.Add(@((Get-JsonText (Limit-Text $kv.Key 14)), ($kv.Value * 100.0 / $span)))
  }
  $S.top = $top
}

function Send-ProcLines {
  # Two short lines (a board line holds at most 480 bytes): the busiest programs and the
  # biggest by memory. Each item: [name, CPU %, MB of private memory, how many processes].
  $p = $S.procs
  if (-not $p) { return }
  foreach ($by in 'cpu', 'mem') {
    $items = foreach ($r in $p[$by]) {
      '["' + (Get-JsonText (Limit-Text $r.n 18)) + '",' + ([double]$r.c).ToString('0.0', $Inv) + ',' +
        [long][Math]::Round($r.m / 1MB) + ',' + $r.k + ']'
    }
    Send-HwLine ('@procs {"by":"' + $by + '","n":' + $p.total + ',"l":[' + ($items -join ',') + ']}')
  }
}

function Update-NetList {
  try {
    $list = New-Object Collections.ArrayList
    foreach ($n in [Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces()) {
      if ([string]$n.OperationalStatus -ne 'Up') { continue }
      $t = [string]$n.NetworkInterfaceType
      if ($t -eq 'Loopback' -or $t -eq 'Tunnel') { continue }
      # virtual switches repeat traffic that the real adapter already counts
      if ($n.Description -match 'Hyper-V|VirtualBox|VMware|vEthernet|Virtual Ethernet|Loopback|Pseudo|WAN Miniport|Npcap') { continue }
      [void]$list.Add($n)
    }
    $S.nics = $list
  } catch { Write-HwLog "Network adapters: $($_.Exception.Message)" -Key 'nets' }
}

function Get-NetRate {
  if (-not $S.nics) { return $null }
  $now = $Clock.ElapsedMilliseconds
  $prev = $S.netPrev
  $cur = @{}; $rx = 0.0; $tx = 0.0; $have = $false
  foreach ($n in $S.nics) {
    try {
      $st = $n.GetIPStatistics()
      $r = [double]$st.BytesReceived; $t = [double]$st.BytesSent
      $cur[$n.Id] = @($r, $t)
      if ($null -ne $prev) {
        $o = $prev[$n.Id]
        if ($null -ne $o -and $r -ge $o[0] -and $t -ge $o[1]) { $rx += $r - $o[0]; $tx += $t - $o[1]; $have = $true }
      }
    } catch {}
  }
  $sec = ($now - $S.netPrevAt) / 1000.0
  $S.netPrev = $cur; $S.netPrevAt = $now
  if (-not $have -or $sec -lt 0.2) { return $null }
  return , @(($rx / 1024 / $sec), ($tx / 1024 / $sec))
}

function Update-Battery {
  try {
    $b = @(Get-CimInstance Win32_Battery -ErrorAction Stop)
    if ($b.Count -eq 0) { $S.bat = 'none'; return }
    $pct = [double]$b[0].EstimatedChargeRemaining
    if ($pct -gt 100) { $pct = 100.0 }
    # 2 = on AC, 3 = full, 6-9 = charging: report 1 whenever the charger is in
    $chg = 0; if (@(2, 3, 6, 7, 8, 9) -contains [int]$b[0].BatteryStatus) { $chg = 1 }
    $S.bat = @($pct, $chg)
  } catch { $S.bat = $null; Write-HwLog "Battery: $($_.Exception.Message)" -Key 'battery' }
}

function Update-Thermal {
  # The hottest thermal zone in degrees C, and the lowest "% passive limit"
  # (100 = heat isn't slowing the CPU; 70 = held to 70 % of its speed).
  if (-not $S.tzCat) { return }
  try {
    $d = $S.tzCat.ReadCategory()
    $hot = $null; $limit = $null
    foreach ($i in $d['High Precision Temperature'].Values) {   # tenths of a kelvin
      $deg = [double]$i.RawValue / 10 - 273.15
      if ($deg -gt -40 -and $deg -lt 150 -and ($null -eq $hot -or $deg -gt $hot)) { $hot = $deg }
    }
    if ($null -eq $hot) {
      foreach ($i in $d['Temperature'].Values) {   # whole kelvins, on older Windows
        $deg = [double]$i.RawValue - 273.15
        if ($deg -gt -40 -and $deg -lt 150 -and ($null -eq $hot -or $deg -gt $hot)) { $hot = $deg }
      }
    }
    foreach ($i in $d['% Passive Limit'].Values) {
      $v = [double]$i.RawValue
      if ($v -gt 0 -and $v -le 100 -and ($null -eq $limit -or $v -lt $limit)) { $limit = $v }
    }
    # Many desktops report a made-up zone that never moves (often 27.8 C):
    # only show one once it has changed by half a degree.
    # Remembered in a file, so a restarted companion shows it straight away.
    if ($null -ne $hot -and -not $S.tzMoves) {
      if ($null -eq $S.tzFirst) { $S.tzFirst = $hot }
      if ([Math]::Abs($hot - $S.tzFirst) -ge 0.5) {
        $S.tzMoves = $true
        try { [IO.File]::WriteAllText($ThermalOkPath, "This PC's thermal zone changes: a real sensor.`r`n") } catch {}
      }
    }
    $S.tz = $hot; $S.tzLimit = $limit
  } catch { $S.tz = $null; $S.tzLimit = $null; Write-HwLog "Thermal zones: $($_.Exception.Message)" -Key 'thermal' }
}

function Initialize-Stats {
  $S.host = Limit-Text $env:COMPUTERNAME 20
  $S.hostJ = Get-JsonText $S.host
  $S.cores = [int][Environment]::ProcessorCount
  $S.os = 'Windows'
  try {
    $os = Get-CimInstance Win32_OperatingSystem -ErrorAction Stop
    $S.os = Limit-Text (([string]$os.Caption) -replace '^Microsoft\s+', '') 24
    $S.boot = $os.LastBootUpTime
  } catch { Write-HwLog "OS info: $($_.Exception.Message)" -Always }
  try {
    Add-Type -AssemblyName Microsoft.VisualBasic -ErrorAction Stop
    $S.ci = New-Object Microsoft.VisualBasic.Devices.ComputerInfo
    $null = $S.ci.AvailablePhysicalMemory
  } catch { $S.ci = $null; Write-HwLog "Memory info: $($_.Exception.Message)" -Always }
  # Counter names are English here; .NET also accepts them on localised Windows,
  # and anything that fails is simply left out of @sys.
  # % Processor Time (busy time), not Task Manager's % Processor Utility: that one is
  # relative to the base clock and reads 150-190 % on a boosting laptop CPU.
  $S.cpuPc = New-HwCounter 'Processor Information' '% Processor Time' '_Total'
  if (-not $S.cpuPc) { $S.cpuPc = New-HwCounter 'Processor' '% Processor Time' '_Total' }
  $S.diskPc = New-HwCounter 'PhysicalDisk' '% Idle Time' '_Total'
  try { $c = New-Object Diagnostics.PerformanceCounterCategory 'GPU Engine'; $null = $c.ReadCategory(); $S.gpuEngCat = $c }
  catch { Write-HwLog "GPU Engine counters not available: $($_.Exception.Message)" -Always }
  try { $c = New-Object Diagnostics.PerformanceCounterCategory 'GPU Adapter Memory'; $null = $c.ReadCategory(); $S.gpuMemCat = $c }
  catch { Write-HwLog "GPU Adapter Memory counters not available: $($_.Exception.Message)" -Always }
  # Temperature. Windows lets ordinary programs read only the ACPI "thermal
  # zones" (usually a sensor in the case: slower and cooler than the CPU
  # itself) and how far heat is holding the CPU back. The CPU's own
  # temperature needs a driver with admin rights. Plus the CPU's speed now
  # (base clock x % Processor Performance, as Task Manager's "Speed").
  try {
    $c = New-Object Diagnostics.PerformanceCounterCategory 'Thermal Zone Information'
    if (@($c.GetInstanceNames()).Count) { $null = $c.ReadCategory(); $S.tzCat = $c }
  } catch { Write-HwLog "Thermal zone counters not available: $($_.Exception.Message)" -Always }
  $S.tzMoves = [IO.File]::Exists($ThermalOkPath)
  $S.freqPc = New-HwCounter 'Processor Information' 'Processor Frequency' '_Total'
  $S.perfPc = New-HwCounter 'Processor Information' '% Processor Performance' '_Total'
  $g = Get-GpuInfo
  if ($g) {
    $S.gname = Get-ShortGpuName $g.name
    $S.gnameJ = Get-JsonText $S.gname
    if ($g.vram -gt 0) { $S.vramTotal = $g.vram / 1GB }
  }
  $S.nvPath = Find-NvSmi
  if ($S.nvPath) { Stop-OrphanNvSmi }
  Update-NetList
}

function Get-SysLine {
  # Built as text directly: this runs every second and generic JSON code costs more
  # CPU in PowerShell than all the measuring. Numbers: invariant, 1 decimal.
  $f = '0.#'
  $p = [Collections.Generic.List[string]]::new(16)
  $p.Add('"host":"' + $S.hostJ + '"')
  $cpu = $null
  if ($S.cpuPc) { try { $cpu = [double]$S.cpuPc.NextValue() } catch { Write-HwLog "CPU counter: $($_.Exception.Message)" -Key 'cpu' } }
  elseif ($null -ne $S.cpuProc) { $cpu = $S.cpuProc }
  if ($null -ne $cpu) { $p.Add('"cpu":' + [Math]::Min(100.0, [Math]::Max(0.0, $cpu)).ToString($f, $Inv)) }
  $p.Add('"cores":' + $S.cores.ToString($Inv))
  if ($S.freqPc -and $S.perfPc) {
    try {
      $ghz = [double]$S.freqPc.NextValue() * [double]$S.perfPc.NextValue() / 100000.0
      if ($ghz -gt 0.1 -and $ghz -lt 10) { $p.Add('"ghz":' + $ghz.ToString($f, $Inv)) }
    } catch { Write-HwLog "CPU speed counter: $($_.Exception.Message)" -Key 'ghz' }
  }
  if ($null -ne $S.tz -and $S.tzMoves) { $p.Add('"tz":' + ([double]$S.tz).ToString($f, $Inv)) }
  if ($null -ne $S.tzLimit) { $p.Add('"thr":' + ([int]$S.tzLimit).ToString($Inv)) }
  if ($S.ci) {
    try {
      $total = [double]$S.ci.TotalPhysicalMemory; $used = $total - [double]$S.ci.AvailablePhysicalMemory
      $p.Add('"mem":[' + ($used / 1GB).ToString($f, $Inv) + ',' + ($total / 1GB).ToString($f, $Inv) + ']')
    } catch { Write-HwLog "Memory: $($_.Exception.Message)" -Key 'mem' }
  }
  $gpu = $S.gpu; $gname = $S.gnameJ; $vu = $S.vramUsed; $vt = $S.vramTotal; $temp = $null
  $nv = $S.nv
  if ($nv -and ($Clock.ElapsedMilliseconds - $nv.at) -lt 6000) { $gpu = $nv.gpu; $gname = $nv.nameJ; $vu = $nv.vu; $vt = $nv.vt; $temp = $nv.temp }
  if ($null -ne $gpu) { $p.Add('"gpu":' + [Math]::Min(100.0, [Math]::Max(0.0, $gpu)).ToString($f, $Inv)) }
  if ($gname) { $p.Add('"gname":"' + $gname + '"') }
  if ($null -ne $vu) {
    $t = 'null'; if ($null -ne $vt) { $t = ([double]$vt).ToString($f, $Inv) }
    $p.Add('"vram":[' + ([double]$vu).ToString($f, $Inv) + ',' + $t + ']')
  }
  if ($null -ne $temp) { $p.Add('"gtemp":' + ([double]$temp).ToString($f, $Inv)) }
  $net = Get-NetRate
  if ($null -ne $net) { $p.Add('"net":[' + $net[0].ToString($f, $Inv) + ',' + $net[1].ToString($f, $Inv) + ']') }
  if ($S.diskPc) {
    try { $p.Add('"disk":' + [Math]::Max(0.0, [Math]::Min(100.0, 100.0 - [double]$S.diskPc.NextValue())).ToString($f, $Inv)) }
    catch { Write-HwLog "Disk counter: $($_.Exception.Message)" -Key 'disk' }
  }
  if ($S.bat -is [string]) { $p.Add('"bat":null') }
  elseif ($null -ne $S.bat) { $p.Add('"bat":[' + ([double]$S.bat[0]).ToString($f, $Inv) + ',' + $S.bat[1].ToString($Inv) + ']') }
  if ($S.boot) { $p.Add('"up":' + ([long]([DateTime]::Now - $S.boot).TotalSeconds).ToString($Inv)) }
  if ($S.locked) { $p.Add('"lock":1') }   # the lock screen is up (Sprig naps meanwhile)
  $line = '@sys {' + [string]::Join(',', $p) + '}'
  if ($S.top) {
    $items = foreach ($x in $S.top) { '["' + $x[0] + '",' + ([double]$x[1]).ToString($f, $Inv) + ']' }
    $withTop = $line.Substring(0, $line.Length - 1) + ',"top":[' + ($items -join ',') + ']}'
    if ($Utf8.GetByteCount($withTop) -lt $MaxLineBytes) { $line = $withTop }
  }
  $line
}

# ------------------------------------------------------------------ network & security checks
# Background runspaces, so the 4-a-second loop never waits for them:
#   net  every 30 s: this PC's network (WiFi, router, DNS, profile, listening
#        ports) and, every 5 minutes, firewall / antivirus / updates / UAC.
#        Local look-ups only: nothing is sent on the network.
#   lan  on request from the board's "LAN devices" tool (ACTIVE): pings every
#        address of this PC's subnet (/24 at most) and reads the ARP table.
#        Only on a network you confirmed on the board as yours (its router's
#        hardware address is remembered), never on any other.
$NetStorePath = Join-Path $DataDir 'networks.json'   # per network: router MAC + DNS baseline, trust, known devices
$Bg = @{ net = $null; lan = $null; upnp = $null; ports = $null; tls = $null; dns = $null; expose = $null; vpn = $null; guest = $null }
# What the 5-minute check reads (kept between the 30-second ones).
$FullCheckKeys = 'fw', 'av', 'defRt', 'defSig', 'updDays', 'uac', 'smb1', 'smb1c', 'llmnr', 'netbios', 'rdp', 'secboot', 'bitlocker', 'sharePub', 'wlans', 'privacy'
# New-device watch (passive, only on a network you confirmed as yours): the
# PC's neighbour tables every 30 s, plus listening (never asking) to the
# announcements devices multicast anyway (mDNS, SSDP).
$Watch = @{ m = $null; s = $null; failed = $false; key = ''; heard = @{}; packets = 0L; since = 0L; pcxHash = ''; pcxAt = 0L }
$S.pendSeq = 0
$NetInfo = $null          # the last network check, plus key / keyHash / alerts
$NetStore = @{}
$NetStoreLoaded = $false
$Due.net = 0L; $Due.netFull = 0L

$NetCheckScript = {
  param([bool]$Full, [string]$PeersFile, [string]$PeerRule)
  $ErrorActionPreference = 'SilentlyContinue'
  $r = @{}
  # Your other PCs over WireGuard (peers.txt: one address or name per line).
  # Only those reached through a WireGuard tunnel count, so nothing is sent to
  # some other machine with that address when the tunnel is down.
  $r.peerIps = @(foreach ($l in @(Get-Content $PeersFile)) {
      $t = ($l -replace '#.*$', '').Trim()
      if (-not $t) { continue }
      $ip = @([Net.Dns]::GetHostAddresses($t) | Where-Object { $_.AddressFamily -eq 'InterNetwork' } | Select-Object -First 1)
      if (-not $ip) { continue }
      $via = Find-NetRoute -RemoteIPAddress ([string]$ip[0]) | Where-Object { $_.InterfaceIndex } | Select-Object -First 1
      $ad = if ($via) { Get-NetAdapter -InterfaceIndex $via.InterfaceIndex } else { $null }
      if ($ad -and "$($ad.InterfaceDescription) $($ad.Name)" -match 'WireGuard') { [string]$ip[0] } })
  $r.peerRule = [bool](Get-NetFirewallRule -DisplayName $PeerRule)
  # Which interface and router lead to the internet (a routing-table look-up, nothing is sent).
  $all = @(Find-NetRoute -RemoteIPAddress 1.1.1.1)
  $route = $all | Where-Object { $_.NextHop } | Select-Object -First 1
  $addr = $all | Where-Object { $_.IPAddress -and $_.PrefixLength } | Select-Object -First 1
  if ($route) {
    $if = [int]$route.InterfaceIndex
    $r.ifIndex = $if; $r.gw = [string]$route.NextHop; $r.ip = [string]$addr.IPAddress; $r.prefix = [int]$addr.PrefixLength
    $nb = Get-NetNeighbor -IPAddress $r.gw -InterfaceIndex $if | Select-Object -First 1
    # (While the WiFi drops, Windows lists the router as 00-00-00-00-00-00: not a real address.)
    if ($nb -and $nb.LinkLayerAddress -and "$($nb.State)" -notin 'Unreachable', 'Incomplete' -and
        [string]$nb.LinkLayerAddress -notmatch '^(00-){5}00$') {
      $mac = [string]$nb.LinkLayerAddress
      $r.gwmac = $mac.Replace('-', ':').ToLower()
      # Another address answering with the router's hardware address is how ARP spoofing looks.
      $r.arpdup = @(Get-NetNeighbor -InterfaceIndex $if -AddressFamily IPv4 |
          Where-Object { $_.LinkLayerAddress -eq $mac -and $_.IPAddress -ne $r.gw -and "$($_.State)" -notin 'Unreachable', 'Incomplete' } |
          ForEach-Object { [string]$_.IPAddress })
    }
    $r.dns = @((Get-DnsClientServerAddress -InterfaceIndex $if -AddressFamily IPv4).ServerAddresses)
    $p = Get-NetConnectionProfile -InterfaceIndex $if | Select-Object -First 1
    $r.cat = [string]$p.NetworkCategory
    $ad = Get-NetAdapter -InterfaceIndex $if
    $r.mymac = ([string]$ad.MacAddress).Replace('-', ':').ToLower()
    $r.wifi = [string]$ad.PhysicalMediaType -match '802\.11|Wireless'
    # IPv6: which devices announce themselves as the router here. A second one,
    # or a different device than the IPv4 router, is how a rogue IPv6 router
    # looks (it slips past the ARP check above). And does this PC get public
    # IPv6 addresses (then the router's IPv6 firewall is what shields devices)?
    $r.v6gw = @(Get-NetRoute -AddressFamily IPv6 -DestinationPrefix '::/0' -InterfaceIndex $if |
        Where-Object { $_.NextHop -and [string]$_.NextHop -ne '::' } | ForEach-Object {
          $h = [string]$_.NextHop
          $nb6 = Get-NetNeighbor -AddressFamily IPv6 -InterfaceIndex $if -IPAddress $h | Select-Object -First 1
          $m6 = if ($nb6 -and $nb6.LinkLayerAddress) { ([string]$nb6.LinkLayerAddress).Replace('-', ':').ToLower() } else { '' }
          , @($h, $m6) })
    $r.v6pub = @(Get-NetIPAddress -AddressFamily IPv6 -InterfaceIndex $if |
        Where-Object { [string]$_.IPAddress -match '^[23]' -and "$($_.AddressState)" -eq 'Preferred' }).Count
    # Devices this PC has heard from lately (its ARP and IPv6 neighbour tables),
    # for the new-device watch. Only read: nothing is sent.
    $r.neigh = @(Get-NetNeighbor -InterfaceIndex $if | Where-Object { "$($_.State)" -notin 'Unreachable', 'Incomplete' -and $_.LinkLayerAddress } |
        ForEach-Object {
          $m = ([string]$_.LinkLayerAddress).ToLower()
          if ($m -notmatch '^(00-00-00-00-00-00|ff-ff-ff-ff-ff-ff|01-00-5e|33-33)') { , @([string]$_.IPAddress, $m.Replace('-', ':')) } })
  }
  if ($r.wifi) {
    $w = @(netsh wlan show interfaces)
    $field = { param($pat) foreach ($l in $w) { if ($l -match "^\s*$pat\s*:\s*(.+?)\s*$") { return $Matches[1] } }; '' }
    if ((& $field 'State') -eq 'connected') {
      $r.ssid = & $field 'SSID'; $r.bssid = (& $field '(?:AP )?BSSID').ToLower(); $r.auth = & $field 'Authentication'
      $r.cipher = & $field 'Cipher'; $r.ch = & $field 'Channel'; $r.band = & $field 'Band'
      if ((& $field 'Signal') -match '(\d+)') { $r.sig = [int]$Matches[1] }   # %, for Internet health
    }
  }
  # Metered (Windows' "metered connection"), for the data meter.
  try {
    $null = [Windows.Networking.Connectivity.NetworkInformation, Windows.Networking.Connectivity, ContentType = WindowsRuntime]
    $cp = [Windows.Networking.Connectivity.NetworkInformation]::GetInternetConnectionProfile()
    if ($cp) { $r.metered = [string]$cp.GetConnectionCost().NetworkCostType -notin 'Unrestricted', 'Unknown' }
  } catch {}
  # Programs that accept connections from the network (not just from this PC).
  $names = @{}
  $r.ports = @(Get-NetTCPConnection -State Listen | Where-Object { [string]$_.LocalAddress -notmatch '^(127\.|::1$)' } |
      Group-Object LocalPort | ForEach-Object {
        $id = $_.Group[0].OwningProcess
        if (-not $names.ContainsKey($id)) { $names[$id] = [string](Get-Process -Id $id).ProcessName }
        , @([int]$_.Name, $names[$id]) } | Sort-Object { $_[0] })
  if ($Full) {
    $r.full = $true
    $r.fw = @(foreach ($n in 'Domain', 'Private', 'Public') {
        $f = Get-NetFirewallProfile -Name $n; if ($f) { [int]("$($f.Enabled)" -eq 'True') } else { -1 } })
    # Antivirus as Windows Security Center sees it; productState: 0x1000 = on, 0x10 = signatures out of date.
    $r.av = @(foreach ($a in @(Get-CimInstance -Namespace root/SecurityCenter2 -ClassName AntiVirusProduct)) {
        $st = [int]$a.productState
        @{ name = [string]$a.displayName; on = [int](($st -band 0x1000) -ne 0); ok = [int](($st -band 0x10) -eq 0) } })
    $mp = Get-MpComputerStatus
    if ($mp) { $r.defRt = [int][bool]$mp.RealTimeProtectionEnabled; $r.defSig = [int]$mp.AntivirusSignatureAge }
    $hf = Get-HotFix | Where-Object { $_.InstalledOn } | Sort-Object InstalledOn -Descending | Select-Object -First 1
    if ($hf) { $r.updDays = [int]((Get-Date) - $hf.InstalledOn).TotalDays }
    $r.uac = [int]((Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System').EnableLUA -eq 1)
    # Windows settings another device on the same network can use against this
    # PC, and the disk / boot protection. All readable without admin rights.
    $smb = Get-SmbServerConfiguration
    $r.smb1 = if ($smb) { [int][bool]$smb.EnableSMB1Protocol } else { -1 }
    $mrx = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\mrxsmb10'   # the SMB1 client driver, if installed
    $r.smb1c = [int]($mrx -and $mrx.Start -ne 4)
    $pol = Get-ItemProperty 'HKLM:\SOFTWARE\Policies\Microsoft\Windows NT\DNSClient'
    $r.llmnr = [int](-not $pol -or $null -eq $pol.EnableMulticast -or [int]$pol.EnableMulticast -ne 0)
    $r.netbios = -1
    if ($r.ifIndex) {
      $nbo = Get-CimInstance Win32_NetworkAdapterConfiguration -Filter "InterfaceIndex=$($r.ifIndex)" | Select-Object -First 1
      if ($nbo) { $r.netbios = [int]([int]$nbo.TcpipNetbiosOptions -ne 2) }   # 2 = turned off
    }
    $ts = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Terminal Server'
    $r.rdp = if ($ts) { [int]([int]$ts.fDenyTSConnections -eq 0) } else { -1 }
    $sb = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\SecureBoot\State'
    $r.secboot = if ($sb -and $null -ne $sb.UEFISecureBootEnabled) { [int]$sb.UEFISecureBootEnabled } else { -1 }
    $bl = $null
    try { $bl = (New-Object -ComObject Shell.Application).NameSpace("$env:SystemDrive\").Self.ExtendedProperty('System.Volume.BitLockerProtection') } catch {}
    $r.bitlocker = if ($null -ne $bl) { [int]$bl } else { -1 }   # 1/3/6 on, 2 off, 4 decrypting, 5 suspended
    # File sharing / network discovery let in on Public networks (not Windows'
    # own Teredo rules, which are on for Public by default and don't share anything).
    $r.sharePub = @(foreach ($g in '@FirewallAPI.dll,-28502', '@FirewallAPI.dll,-32752') {
        Get-NetFirewallRule -Group $g | Where-Object { "$($_.Enabled)" -eq 'True' -and "$($_.Direction)" -eq 'Inbound' -and
            "$($_.Profile)" -match 'Public|Any' -and [string]$_.Name -notmatch 'Teredo' } |
          Select-Object -First 1 | ForEach-Object { [string]$_.DisplayGroup } })
    # The WiFi networks this PC remembers: open ones it joins by itself are
    # what a fake hotspot with the same name catches.
    $r.wlans = @(foreach ($l in @(netsh wlan show profiles)) {
        if ($l -notmatch '^\s*All User Profile\s*:\s*(.+?)\s*$') { continue }
        $wn = $Matches[1]; $auth = @(); $ciph = @(); $auto = $false; $hidden = $false
        foreach ($m in @(netsh wlan show profile name="$wn")) {
          if ($m -match '^\s*Authentication\s*:\s*(.+?)\s*$') { $auth += $Matches[1] }
          elseif ($m -match '^\s*Cipher\s*:\s*(.+?)\s*$') { $ciph += $Matches[1] }
          elseif ($m -match '^\s*Connection mode\s*:\s*(.+?)\s*$') { $auto = $Matches[1] -match 'automatic' }
          elseif ($m -match '^\s*Network broadcast\s*:\s*(.+?)\s*$') { $hidden = $Matches[1] -match 'even if' }   # "connect even if not broadcasting"
        }
        @{ name = $wn; auth = @($auth | Select-Object -Unique); cipher = @($ciph | Select-Object -Unique); auto = $auto; hidden = $hidden } })
    # Windows privacy settings (reading only, no admin): diagnostic data,
    # the advertising ID, tailored experiences, and which apps may use the
    # location, camera and microphone.
    $pv = @{}
    $prop = { param($path, $name) $x = Get-ItemProperty -Path $path -Name $name -ErrorAction SilentlyContinue; if ($x) { $x.$name } else { $null } }
    $tel = & $prop 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\DataCollection' 'AllowTelemetry'
    if ($null -eq $tel) { $tel = & $prop 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\DataCollection' 'AllowTelemetry' }
    if ($null -ne $tel) { $pv.telemetry = [int]$tel }
    $ad = & $prop 'HKCU:\Software\Microsoft\Windows\CurrentVersion\AdvertisingInfo' 'Enabled'
    if ($null -ne $ad) { $pv.adId = [int]$ad }
    $tx = & $prop 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Privacy' 'TailoredExperiencesWithDiagnosticDataEnabled'
    if ($null -ne $tx) { $pv.tailored = [int]$tx }
    $loc = & $prop 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\location' 'Value'
    if ($loc) { $pv.location = [string]$loc }
    foreach ($cap in 'location', 'webcam', 'microphone') {
      $root = "HKCU:\Software\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\$cap"
      $apps = @(Get-ChildItem -Path $root -ErrorAction SilentlyContinue | Where-Object { $_.PSChildName -ne 'NonPackaged' -and (& $prop $_.PSPath 'Value') -eq 'Allow' } |
          ForEach-Object { ($_.PSChildName -replace '_[a-z0-9]{13}$', '') -replace '^.*\.', '' })   # "AnthropicPBC.Claude_..." -> "Claude"
      $np = @(Get-ChildItem -Path "$root\NonPackaged" -ErrorAction SilentlyContinue | Where-Object { (& $prop $_.PSPath 'Value') -eq 'Allow' } |
          ForEach-Object { (($_.PSChildName -split '#')[-1]) -replace '\.exe$', '' })
      $pv["apps_$cap"] = @($apps + $np | Where-Object { $_ } | Select-Object -Unique)
    }
    $r.privacy = $pv
  }
  $r
}

$LanScanScript = {
  param([int]$If, [string]$Ip, [int]$Prefix, [string]$MyMac)
  $ErrorActionPreference = 'SilentlyContinue'
  $o = @($Ip.Split('.') | ForEach-Object { [int]$_ })
  $plen = [Math]::Max($Prefix, 24)          # never more than the /24 around this PC
  $size = [int][Math]::Pow(2, 32 - $plen); $base = $o[3] - ($o[3] % $size)
  $targets = @(for ($h = $base + 1; $h -lt $base + $size - 1; $h++) { "$($o[0]).$($o[1]).$($o[2]).$h" })
  $pings = @(foreach ($t in $targets) { try { @{ ip = $t; task = (New-Object Net.NetworkInformation.Ping).SendPingAsync($t, 800) } } catch {} })
  try { $null = [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($pings | ForEach-Object { $_.task }), 6000) } catch {}
  $replied = @{}
  foreach ($p in $pings) { if ("$($p.task.Status)" -eq 'RanToCompletion' -and "$($p.task.Result.Status)" -eq 'Success') { $replied[$p.ip] = $true } }
  Start-Sleep -Milliseconds 400
  $inNet = @{}; foreach ($t in $targets) { $inNet[$t] = $true }
  $dev = @{}
  foreach ($n in @(Get-NetNeighbor -InterfaceIndex $If -AddressFamily IPv4)) {
    $a = [string]$n.IPAddress; $m = [string]$n.LinkLayerAddress; $st = "$($n.State)"
    if (-not $inNet[$a] -or $st -in 'Unreachable', 'Incomplete') { continue }
    if (-not $m -or $m -eq '00-00-00-00-00-00' -or $m -eq 'FF-FF-FF-FF-FF-FF') { continue }
    $dev[$a] = @{ ip = $a; mac = $m.Replace('-', ':').ToLower(); live = [bool]($replied[$a] -or $st -in 'Reachable', 'Delay', 'Probe') }
  }
  foreach ($a in $replied.Keys) { if (-not $dev[$a]) { $dev[$a] = @{ ip = $a; mac = ''; live = $true } } }
  $dev[$Ip] = @{ ip = $Ip; mac = $MyMac; live = $true }

  # Names and types: ask devices to announce themselves the standard way
  # phones and TVs use (mDNS / DNS-SD and SSDP), on this network only.
  $info = @{}   # ip -> @{ fn; inst; kind; model; ssdpName; ssdpKind }
  $note = { param($ip, $k, $v) if (-not $v -or -not $inNet[$ip]) { return }; if (-not $info[$ip]) { $info[$ip] = @{} }; if (-not $info[$ip][$k]) { $info[$ip][$k] = [string]$v } }
  $kinds = @{ '_googlecast._tcp' = 'Chromecast'; '_airplay._tcp' = 'AirPlay'; '_raop._tcp' = 'AirPlay speaker'
    '_companion-link._tcp' = 'Apple device'; '_ipp._tcp' = 'printer'; '_printer._tcp' = 'printer'; '_pdl-datastream._tcp' = 'printer'
    '_hap._tcp' = 'HomeKit'; '_spotify-connect._tcp' = 'speaker'; '_sonos._tcp' = 'Sonos'; '_amzn-wplay._tcp' = 'Amazon device'
    '_smb._tcp' = 'file sharing'; '_matter._tcp' = 'Matter'; '_workstation._tcp' = 'computer'; '_device-info._tcp' = '' }
  $readName = {   # a DNS name at $p, following compression pointers: @(name, position after it)
    param([byte[]]$b, [int]$p)
    $labels = New-Object Collections.Generic.List[string]; $next = -1; $guard = 0
    while ($p -lt $b.Length -and $guard++ -lt 64) {
      $l = [int]$b[$p]
      if ($l -eq 0) { $p++; break }
      if (($l -band 0xC0) -eq 0xC0) { if ($next -lt 0) { $next = $p + 2 }; $p = (($l -band 0x3F) -shl 8) -bor $b[$p + 1]; continue }
      if ($p + 1 + $l -gt $b.Length) { break }
      $labels.Add([Text.Encoding]::UTF8.GetString($b, $p + 1, $l)); $p += 1 + $l
    }
    if ($next -lt 0) { $next = $p }
    , @(($labels -join '.'), $next)
  }
  $readMdns = {
    param([byte[]]$b, [string]$from)
    if ($b.Length -lt 12) { return }
    $qd = ($b[4] -shl 8) -bor $b[5]
    $rr = (($b[6] -shl 8) -bor $b[7]) + (($b[8] -shl 8) -bor $b[9]) + (($b[10] -shl 8) -bor $b[11])
    $p = 12
    for ($i = 0; $i -lt $qd; $i++) { $p = (& $readName $b $p)[1] + 4 }
    for ($i = 0; $i -lt $rr -and $p + 10 -le $b.Length; $i++) {
      $r = & $readName $b $p; $owner = $r[0]; $p = $r[1]
      if ($p + 10 -gt $b.Length) { break }
      $type = ($b[$p] -shl 8) -bor $b[$p + 1]; $len = ($b[$p + 8] -shl 8) -bor $b[$p + 9]; $d = $p + 10; $p = $d + $len
      if ($p -gt $b.Length) { break }
      if ($type -eq 12) {       # PTR: service -> instance name
        $svc = $owner -replace '\.local$', ''
        $inst = ((& $readName $b $d)[0]) -replace '\._[^.]+\._(tcp|udp)\.local$', ''
        if ($kinds.ContainsKey($svc)) { & $note $from 'kind' $kinds[$svc]; if ($svc -ne '_device-info._tcp') { & $note $from 'inst' $inst } }
      } elseif ($type -eq 16) { # TXT: fn= friendly name, md= / model= / ty= / am= model
        $q = $d
        while ($q -lt $d + $len) {
          $l = [int]$b[$q]; if ($q + 1 + $l -gt $b.Length) { break }
          $s = [Text.Encoding]::UTF8.GetString($b, $q + 1, $l); $q += 1 + $l
          if ($s -match '^fn=(.+)') { & $note $from 'fn' $Matches[1] }
          elseif ($s -match '^(md|model|ty|am|usb_MDL)=(.+)') { & $note $from 'model' $Matches[2] }
        }
      }
    }
  }
  $mq = New-Object Collections.Generic.List[byte]
  $mq.AddRange([byte[]](0, 0, 0, 0, 0, $kinds.Count, 0, 0, 0, 0, 0, 0))
  foreach ($s in $kinds.Keys) {
    foreach ($label in "$s.local".Split('.')) { $mq.Add([byte]$label.Length); $mq.AddRange([Text.Encoding]::ASCII.GetBytes($label)) }
    $mq.Add(0); $mq.AddRange([byte[]](0, 12, 0x80, 1))   # PTR, class IN, "answer me directly" (unicast)
  }
  $ssdp = [Text.Encoding]::ASCII.GetBytes("M-SEARCH * HTTP/1.1`r`nHOST: 239.255.255.250:1900`r`nMAN: `"ssdp:discover`"`r`nMX: 2`r`nST: ssdp:all`r`n`r`n")
  $um = $null; $us = $null; $locs = @{}
  try {
    $um = New-Object Net.Sockets.UdpClient(0); $us = New-Object Net.Sockets.UdpClient(0)
    $mEp = New-Object Net.IPEndPoint ([Net.IPAddress]::Parse('224.0.0.251')), 5353
    $sEp = New-Object Net.IPEndPoint ([Net.IPAddress]::Parse('239.255.255.250')), 1900
    $mb = $mq.ToArray()
    for ($k = 0; $k -lt 2; $k++) { $null = $um.Send($mb, $mb.Length, $mEp); $null = $us.Send($ssdp, $ssdp.Length, $sEp); Start-Sleep -Milliseconds 150 }
    $until = (Get-Date).AddSeconds(3)
    while ((Get-Date) -lt $until) {
      $any = $false
      foreach ($u in $um, $us) {
        while ($u.Available -gt 0) {
          $any = $true
          $from = New-Object Net.IPEndPoint ([Net.IPAddress]::Any), 0
          $data = $u.Receive([ref]$from); $src = [string]$from.Address
          if ($u -eq $um) { try { & $readMdns $data $src } catch {} }
          else {
            $t = [Text.Encoding]::ASCII.GetString($data)
            if ($t -match '(?im)^LOCATION:\s*(\S+)' -and $inNet[$src] -and -not $locs[$src]) { $locs[$src] = $Matches[1] }
          }
        }
      }
      if (-not $any) { Start-Sleep -Milliseconds 30 }
    }
  } catch {} finally { if ($um) { $um.Close() }; if ($us) { $us.Close() } }
  # SSDP devices describe themselves in a small XML file: name, maker, model.
  $descs = @(foreach ($kv in @($locs.GetEnumerator() | Select-Object -First 16)) {
      try { $rq = [Net.WebRequest]::Create($kv.Value); $rq.Timeout = 2000; @{ ip = $kv.Key; task = $rq.GetResponseAsync() } } catch {} })
  try { $null = [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($descs | ForEach-Object { $_.task }), 2500) } catch {}
  foreach ($x in $descs) {
    if ("$($x.task.Status)" -ne 'RanToCompletion') { continue }
    try {
      $rd = New-Object IO.StreamReader ($x.task.Result.GetResponseStream()); $xml = [xml]$rd.ReadToEnd(); $rd.Close()
      $dv = $xml.SelectSingleNode("//*[local-name()='device']")
      $fn = $dv.SelectSingleNode("*[local-name()='friendlyName']").InnerText
      $mk = $dv.SelectSingleNode("*[local-name()='manufacturer']").InnerText
      $mo = $dv.SelectSingleNode("*[local-name()='modelName']").InnerText
      & $note $x.ip 'ssdpName' $fn
      & $note $x.ip 'ssdpKind' ((@($mk, $mo) | Where-Object { $_ }) -join ' ')
    } catch {}
  }
  foreach ($a in $info.Keys) { if (-not $dev[$a]) { $dev[$a] = @{ ip = $a; mac = ''; live = $true } } }

  $looks = @(foreach ($d in $dev.Values) { try { @{ d = $d; task = [Net.Dns]::GetHostEntryAsync($d.ip) } } catch {} })
  try { $null = [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($looks | ForEach-Object { $_.task }), 4000) } catch {}
  foreach ($l in $looks) {
    if ("$($l.task.Status)" -eq 'RanToCompletion' -and $l.task.Result.HostName -and $l.task.Result.HostName -ne $l.d.ip) { $l.d.rdns = [string]$l.task.Result.HostName }
  }
  foreach ($d in $dev.Values) {
    $i = $info[$d.ip]
    $d.name = @($i.fn, $i.inst, $i.ssdpName, $d.rdns) | Where-Object { $_ } | Select-Object -First 1
    $d.kind = @($i.model, $i.kind, $i.ssdpKind) | Where-Object { $_ } | Select-Object -First 1
  }
  # A second router? Ask who hands out addresses: one DHCP "discover" from
  # this PC's own hardware address, broadcast. The offers are only read (no
  # address is taken); more than one server is how a rogue router looks.
  $dh = @{ __dhcp = $true; servers = @(); error = '' }
  $u = New-Object Net.Sockets.UdpClient
  try {
    $u.Client.SetSocketOption([Net.Sockets.SocketOptionLevel]::Socket, [Net.Sockets.SocketOptionName]::ReuseAddress, $true)
    $u.Client.Bind((New-Object Net.IPEndPoint ([Net.IPAddress]::Any), 68))   # beside Windows' own DHCP client
    $u.EnableBroadcast = $true
    $xid = [byte[]]@((Get-Random -Max 256), (Get-Random -Max 256), (Get-Random -Max 256), (Get-Random -Max 256))
    $pk = New-Object byte[] 300
    $pk[0] = 1; $pk[1] = 1; $pk[2] = 6                       # a request, Ethernet, 6-byte address
    [Array]::Copy($xid, 0, $pk, 4, 4)
    $pk[10] = 0x80                                            # "answer by broadcast"
    $mb = @($MyMac.Split(':-'.ToCharArray()) | Where-Object { $_ } | ForEach-Object { [Convert]::ToByte($_, 16) })
    for ($k = 0; $k -lt [Math]::Min(6, $mb.Count); $k++) { $pk[28 + $k] = $mb[$k] }
    $opt = [byte[]]@(99, 130, 83, 99, 53, 1, 1, 55, 3, 1, 3, 6, 255)   # magic cookie; DISCOVER; ask subnet, router, DNS
    [Array]::Copy($opt, 0, $pk, 236, $opt.Length)
    $null = $u.Send($pk, $pk.Length, (New-Object Net.IPEndPoint ([Net.IPAddress]::Broadcast), 67))
    $until = (Get-Date).AddSeconds(3)
    while ((Get-Date) -lt $until) {
      if ($u.Available -le 0) { Start-Sleep -Milliseconds 30; continue }
      $from = New-Object Net.IPEndPoint ([Net.IPAddress]::Any), 0
      $b = $u.Receive([ref]$from)
      if ($b.Length -lt 244 -or $b[0] -ne 2 -or $b[4] -ne $xid[0] -or $b[5] -ne $xid[1] -or $b[6] -ne $xid[2] -or $b[7] -ne $xid[3]) { continue }
      $k = 240; $type = 0; $sid = ''
      while ($k + 1 -lt $b.Length -and $b[$k] -ne 255) {
        if ($b[$k] -eq 0) { $k++; continue }
        $len = $b[$k + 1]
        if ($b[$k] -eq 53 -and $len -ge 1) { $type = $b[$k + 2] }
        if ($b[$k] -eq 54 -and $len -eq 4) { $sid = '{0}.{1}.{2}.{3}' -f $b[$k + 2], $b[$k + 3], $b[$k + 4], $b[$k + 5] }
        $k += 2 + $len
      }
      if ($type -eq 2) {   # an offer
        $srv = if ($sid) { $sid } else { [string]$from.Address }
        if ($dh.servers -notcontains $srv) { $dh.servers += $srv }
      }
    }
  } catch { $dh.error = $_.Exception.Message } finally { $u.Close() }
  @($dev.Values | Sort-Object { [int]($_.ip.Split('.')[3]) }) + @($dh)
}

# Router openings (ACTIVE): asks the router, over UPnP, which ports it has
# opened to the internet and for which device. Read-only: nothing is changed.
$UpnpScript = {
  param([string]$Gw)
  $ErrorActionPreference = 'SilentlyContinue'
  $out = @{ found = $false; maps = @() }
  $st = 'urn:schemas-upnp-org:device:InternetGatewayDevice:1'
  $msg = [Text.Encoding]::ASCII.GetBytes("M-SEARCH * HTTP/1.1`r`nHOST: 239.255.255.250:1900`r`nMAN: `"ssdp:discover`"`r`nMX: 2`r`nST: $st`r`n`r`n")
  $u = New-Object Net.Sockets.UdpClient(0)
  $ep = New-Object Net.IPEndPoint ([Net.IPAddress]::Parse('239.255.255.250')), 1900
  for ($k = 0; $k -lt 2; $k++) { $null = $u.Send($msg, $msg.Length, $ep); Start-Sleep -Milliseconds 150 }
  $loc = $null; $locFrom = $null
  $until = (Get-Date).AddSeconds(3)
  while ((Get-Date) -lt $until -and -not ($loc -and $locFrom -eq $Gw)) {
    if ($u.Available -le 0) { Start-Sleep -Milliseconds 30; continue }
    $from = New-Object Net.IPEndPoint ([Net.IPAddress]::Any), 0
    $t = [Text.Encoding]::ASCII.GetString($u.Receive([ref]$from))
    if ($t -match '(?im)^LOCATION:\s*(\S+)' -and (-not $loc -or [string]$from.Address -eq $Gw)) { $loc = $Matches[1]; $locFrom = [string]$from.Address }
  }
  $u.Close()
  if (-not $loc) { return $out }
  $out.found = $true; $out.from = $locFrom
  $get = { param($url) $rq = [Net.WebRequest]::Create($url); $rq.Timeout = 3000; $rs = $rq.GetResponse(); $rd = New-Object IO.StreamReader ($rs.GetResponseStream()); $s = $rd.ReadToEnd(); $rd.Close(); $s }
  try { $xml = [xml](& $get $loc) } catch { $out.error = "couldn't read its description"; return $out }
  $root = $xml.SelectSingleNode("//*[local-name()='device']")
  $out.name = $root.SelectSingleNode("*[local-name()='friendlyName']").InnerText
  $out.model = ((@($root.SelectSingleNode("*[local-name()='manufacturer']").InnerText, $root.SelectSingleNode("*[local-name()='modelName']").InnerText) | Where-Object { $_ }) -join ' ')
  $mn = $root.SelectSingleNode("*[local-name()='modelNumber']")
  if ($mn) { $out.modelNum = $mn.InnerText }   # often the firmware version
  $svc = $xml.SelectNodes("//*[local-name()='service']") | Where-Object { $_.SelectSingleNode("*[local-name()='serviceType']").InnerText -match 'WAN(IP|PPP)Connection' } | Select-Object -First 1
  if (-not $svc) { $out.error = 'no port-mapping service'; return $out }
  $stype = $svc.SelectSingleNode("*[local-name()='serviceType']").InnerText
  $ctl = New-Object Uri ((New-Object Uri $loc), $svc.SelectSingleNode("*[local-name()='controlURL']").InnerText)
  $soap = {
    param($action, $argXml)
    $body = "<?xml version=`"1.0`"?><s:Envelope xmlns:s=`"http://schemas.xmlsoap.org/soap/envelope/`" s:encodingStyle=`"http://schemas.xmlsoap.org/soap/encoding/`"><s:Body><u:$action xmlns:u=`"$stype`">$argXml</u:$action></s:Body></s:Envelope>"
    $rq = [Net.HttpWebRequest]::Create($ctl); $rq.Method = 'POST'; $rq.Timeout = 3000
    $rq.ContentType = 'text/xml; charset="utf-8"'; $rq.Headers.Add('SOAPAction', "`"$stype#$action`"")
    $bytes = [Text.Encoding]::UTF8.GetBytes($body); $rq.ContentLength = $bytes.Length
    $w = $rq.GetRequestStream(); $w.Write($bytes, 0, $bytes.Length); $w.Close()
    $rs = $rq.GetResponse(); $rd = New-Object IO.StreamReader ($rs.GetResponseStream()); $x = [xml]$rd.ReadToEnd(); $rd.Close(); $x
  }
  $field = { param($x, $n) $node = $x.SelectSingleNode("//*[local-name()='$n']"); if ($node) { $node.InnerText } else { '' } }
  try { $out.ext = & $field (& $soap 'GetExternalIPAddress' '') 'NewExternalIPAddress' } catch {}
  $maps = New-Object Collections.Generic.List[object]
  for ($i = 0; $i -lt 64; $i++) {   # the router's port-forwarding list, one entry at a time, until it says "no more"
    try { $x = & $soap 'GetGenericPortMappingEntry' "<NewPortMappingIndex>$i</NewPortMappingIndex>" } catch { break }
    $enabled = & $field $x 'NewEnabled'
    $maps.Add(@{
        ext    = [int](& $field $x 'NewExternalPort')
        proto  = [string](& $field $x 'NewProtocol')
        port   = [int](& $field $x 'NewInternalPort')
        client = [string](& $field $x 'NewInternalClient')
        on     = ($enabled -eq '1' -or $enabled -eq 'true')
        desc   = [string](& $field $x 'NewPortMappingDescription')
        remote = [string](& $field $x 'NewRemoteHost')
      })
  }
  $out.maps = @($maps)
  $out
}

# Open ports (ACTIVE): tries a short list of telling TCP ports on each device
# ("does it answer?"), then reads what each open one says about itself, the
# way any client starts a conversation: an SSH/FTP greeting, a web server's
# name, which TLS version and certificate, whether file sharing still accepts
# SMBv1, whether a VNC screen asks for a password. Never logs in.
$PortsScript = {
  param([string[]]$Ips)
  $ErrorActionPreference = 'SilentlyContinue'
  $ports = 21, 22, 23, 80, 443, 445, 554, 1883, 3389, 5555, 5900, 7547, 8080, 8443, 8554, 9100
  $tries = New-Object Collections.Generic.List[object]
  foreach ($ip in $Ips) {
    foreach ($p in $ports) {
      try { $c = New-Object Net.Sockets.TcpClient; $tries.Add(@{ ip = $ip; port = $p; c = $c; task = $c.ConnectAsync($ip, $p) }) } catch {}
    }
  }
  try { $null = [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($tries | ForEach-Object { $_.task }), 2500) } catch {}
  $open = @{}
  foreach ($t in $tries) {
    if ("$($t.task.Status)" -eq 'RanToCompletion' -and $t.c.Connected) { if (-not $open[$t.ip]) { $open[$t.ip] = New-Object Collections.Generic.List[int] }; $open[$t.ip].Add($t.port) }
    try { $t.c.Close() } catch {}
  }

  $ascii = [Text.Encoding]::ASCII
  $probe = {
    param([string]$ip, [int]$p)
    $c = New-Object Net.Sockets.TcpClient
    $o = @{}
    try {
      if (-not $c.ConnectAsync($ip, $p).Wait(1000)) { return $o }
      $c.ReceiveTimeout = 1000; $c.SendTimeout = 1000
      $st = $c.GetStream()
      $read = { param([int]$max) $b = New-Object byte[] $max; $got = 0; try { $got = $st.Read($b, 0, $max) } catch {}; if ($got -gt 0) { , [byte[]]$b[0..($got - 1)] } else { , [byte[]]@() } }
      $send = { param([byte[]]$x) $st.Write($x, 0, $x.Length) }
      if ($p -in 21, 22) {          # FTP and SSH greet first
        $t = $ascii.GetString((& $read 256))
        $o.banner = (($t -split "`r?`n")[0]).Trim()
      } elseif ($p -in 80, 8080, 7547) {
        & $send $ascii.GetBytes("HEAD / HTTP/1.0`r`nHost: $ip`r`nUser-Agent: HomeWatch`r`n`r`n")
        $t = $ascii.GetString((& $read 4096))
        if ($t -match '^HTTP/\S+\s+(\d+)') { $o.status = [int]$Matches[1] }
        if ($t -match '(?im)^Server:\s*(.+?)\s*$') { $o.server = $Matches[1] }
        if ($t -match '(?im)^Location:\s*(\S+)') { $o.location = $Matches[1] }
        if ($t -match '(?im)^WWW-Authenticate:\s*Basic') { $o.basic = $true }
      } elseif ($p -in 554, 8554) {
        & $send $ascii.GetBytes("OPTIONS rtsp://${ip}:$p/ RTSP/1.0`r`nCSeq: 1`r`nUser-Agent: HomeWatch`r`n`r`n")
        $t = $ascii.GetString((& $read 2048))
        if ($t -match '(?im)^Server:\s*(.+?)\s*$') { $o.server = $Matches[1] }
        # Does a stream play without a password? Ask to describe it at a few
        # common addresses, with no login: 401 = it wants a password, 200 = it
        # would play for anyone.
        $seq = 2
        foreach ($path in '/', '/live', '/stream1', '/h264', '/11', '/Streaming/Channels/101', '/cam/realmonitor?channel=1&subtype=0') {
          & $send $ascii.GetBytes("DESCRIBE rtsp://${ip}:$p$path RTSP/1.0`r`nCSeq: $seq`r`nAccept: application/sdp`r`nUser-Agent: HomeWatch`r`n`r`n")
          $seq++
          $t = $ascii.GetString((& $read 4096))
          if ($t -notmatch '^RTSP/\S+\s+(\d+)') { break }   # it stopped answering
          $code = [int]$Matches[1]
          if ($code -eq 200) { $o.rtspOpen = $path; break }
          if ($code -eq 401) { $o.rtspAuth = $true }
        }
      } elseif ($p -in 443, 8443) {
        $cap = @{}
        $cb = { param($s, $cert, $chain, $errors) $cap.cert = $cert; $cap.errors = [string]$errors; $true }.GetNewClosure()
        $ssl = New-Object Net.Security.SslStream ($st, $false, [Net.Security.RemoteCertificateValidationCallback]$cb)
        $protos = 'Tls, Tls11, Tls12'
        if ([enum]::GetNames([Security.Authentication.SslProtocols]) -contains 'Tls13') { $protos += ', Tls13' }
        try {
          $ssl.AuthenticateAsClient($ip, $null, [Security.Authentication.SslProtocols]$protos, $false)
          $o.tls = [string]$ssl.SslProtocol
          if ($cap.cert) {
            $x = New-Object Security.Cryptography.X509Certificates.X509Certificate2 $cap.cert
            $o.selfSigned = $x.Subject -eq $x.Issuer
            $o.expired = $x.NotAfter -lt (Get-Date)
          }
        } catch { $o.tlsFail = $true } finally { $ssl.Dispose() }
      } elseif ($p -eq 445) {
        # SMB "negotiate" offering only the old SMBv1 dialect (NT LM 0.12): a
        # server that still speaks it answers in kind; an up-to-date one refuses.
        & $send ([byte[]](0x00, 0x00, 0x00, 0x2f, 0xff, 0x53, 0x4d, 0x42, 0x72, 0, 0, 0, 0, 0x18, 0x01, 0x48, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0xff, 0xff, 0xff, 0xfe, 0, 0, 0, 0, 0x00, 0x0c, 0x00, 0x02) + $ascii.GetBytes('NT LM 0.12') + [byte[]](0))
        $b = & $read 512
        $o.smb1 = $b.Length -ge 13 -and $b[4] -eq 0xff -and $b[5] -eq 0x53 -and $b[6] -eq 0x4d -and $b[7] -eq 0x42 -and $b[8] -eq 0x72 -and
          $b[9] -eq 0 -and $b[10] -eq 0 -and $b[11] -eq 0 -and $b[12] -eq 0
      } elseif ($p -eq 5900) {
        # VNC: the server names its version, then the ways in it offers (1 = no password).
        $v = $ascii.GetString((& $read 12))
        if ($v -match '^RFB (\d{3})\.(\d{3})') {
          $o.banner = $v.Trim()
          $minor = [int]$Matches[2]
          if ([int]$Matches[1] -eq 3 -and $minor -lt 7) {
            & $send $ascii.GetBytes("RFB 003.003`n")
            $b = & $read 4
            if ($b.Length -eq 4) { $o.vncTypes = @([int]$b[3]) }
          } else {
            & $send $ascii.GetBytes("RFB 003.008`n")
            $b = & $read 64
            if ($b.Length -ge 2 -and $b[0] -gt 0) { $o.vncTypes = @($b[1..([Math]::Min($b.Length - 1, [int]$b[0]))] | ForEach-Object { [int]$_ }) }
          }
        }
      }
    } catch {} finally { try { $c.Close() } catch {} }
    $o
  }
  $asked = 0
  @(foreach ($ip in $Ips) {
      $info = @{}
      foreach ($p in @(if ($open[$ip]) { $open[$ip] })) {
        if ($p -notin 21, 22, 80, 443, 445, 554, 5900, 7547, 8080, 8443, 8554 -or $asked -ge 30) { continue }   # at most ~1 minute
        $asked++
        $i = & $probe $ip $p
        if ($i.Count) { $info["$p"] = $i }
      }
      @{ ip = $ip; open = @(if ($open[$ip]) { $open[$ip] | Sort-Object }); info = $info }
    })
}

# Guest network (ACTIVE): from the network the PC is on now (your guest WiFi),
# tries to reach the devices of your other networks: a ping and a few ports
# each, "does it answer?" only. Also: does the router's admin page answer here?
$GuestScript = {
  param([string[]]$Ips, [string]$Gw, [int]$If)
  $ErrorActionPreference = 'SilentlyContinue'
  $ports = 22, 80, 139, 443, 445, 554, 8009, 8080, 9100, 62078
  $tries = New-Object Collections.Generic.List[object]
  $pings = New-Object Collections.Generic.List[object]
  foreach ($ip in $Ips) {
    try { $pings.Add(@{ ip = $ip; task = (New-Object Net.NetworkInformation.Ping).SendPingAsync($ip, 1200) }) } catch {}
    foreach ($p in $ports) { try { $c = New-Object Net.Sockets.TcpClient; $tries.Add(@{ ip = $ip; port = $p; c = $c; task = $c.ConnectAsync($ip, $p) }) } catch {} }
  }
  foreach ($p in 80, 443, 8080, 8443) { try { $c = New-Object Net.Sockets.TcpClient; $tries.Add(@{ ip = "gw:$Gw"; port = $p; c = $c; task = $c.ConnectAsync($Gw, $p) }) } catch {} }
  $all = @($tries | ForEach-Object { $_.task }) + @($pings | ForEach-Object { $_.task })
  try { $null = [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]$all, 3000) } catch {}
  $hit = @{}
  foreach ($t in $pings) {
    if ("$($t.task.Status)" -eq 'RanToCompletion' -and "$($t.task.Result.Status)" -eq 'Success') { $hit[$t.ip] = @{ ip = $t.ip; ping = $true; open = @() } }
  }
  foreach ($t in $tries) {
    if ("$($t.task.Status)" -eq 'RanToCompletion' -and $t.c.Connected) {
      if (-not $hit[$t.ip]) { $hit[$t.ip] = @{ ip = $t.ip; ping = $false; open = @() } }
      $hit[$t.ip].open += $t.port
    }
    try { $t.c.Close() } catch {}
  }
  # Addresses on this very network answer through no router at all: their hardware address says which device it is.
  foreach ($h in $hit.Values) {
    $nb = Get-NetNeighbor -InterfaceIndex $If -IPAddress $h.ip -AddressFamily IPv4 | Select-Object -First 1
    if ($nb -and $nb.LinkLayerAddress) { $h.mac = ([string]$nb.LinkLayerAddress).Replace('-', ':').ToLower() }
  }
  @{ hits = @($hit.Values); tried = $Ips.Count }
}

# ---- checks that are fine on any network (Security list on the board, run on request) ----

# HTTPS check: opens five well-known HTTPS sites (the handshake only) and
# notes who signed each certificate and whether Windows trusts it.
$TlsScript = {
  $ErrorActionPreference = 'SilentlyContinue'
  $sites = 'www.google.com', 'www.microsoft.com', 'github.com', 'www.wikipedia.org', 'www.cloudflare.com'
  foreach ($h in $sites) {
    $r = @{ host = $h }
    $c = $null; $ssl = $null
    try {
      $c = New-Object Net.Sockets.TcpClient
      if (-not $c.ConnectAsync($h, 443).Wait(5000)) { throw 'no answer' }
      $c.ReceiveTimeout = 5000; $c.SendTimeout = 5000
      $cap = @{}
      $cb = { param($s, $cert, $chain, $errors)
        $cap.errors = [string]$errors; $cap.issuer = [string]$cert.Issuer
        if ($chain -and $chain.ChainElements.Count) { $cap.root = [string]$chain.ChainElements[$chain.ChainElements.Count - 1].Certificate.Subject }
        $true }.GetNewClosure()
      $ssl = New-Object Net.Security.SslStream ($c.GetStream(), $false, [Net.Security.RemoteCertificateValidationCallback]$cb)
      $ssl.AuthenticateAsClient($h)
      $r.errors = $cap.errors; $r.issuer = $cap.issuer; $r.root = $cap.root
    } catch { $r.error = if ($_.Exception.InnerException) { $_.Exception.InnerException.Message } else { $_.Exception.Message } }
    finally { if ($ssl) { $ssl.Dispose() }; if ($c) { $c.Close() } }
    $r
  }
}

# DNS check: looks up five well-known sites with this PC's DNS and makes each
# address prove (with a valid certificate) that it really is that site; asks
# for a name that can't exist; reads the hosts file.
$DnsScript = {
  $ErrorActionPreference = 'SilentlyContinue'
  $out = @{ sites = @(); hosts = @() }
  foreach ($h in 'www.google.com', 'github.com', 'www.wikipedia.org', 'www.microsoft.com', 'www.amazon.com') {
    $r = @{ host = $h }
    $ips = @(Resolve-DnsName -Name $h -Type A -DnsOnly -NoHostsFile -QuickTimeout | Where-Object { $_.Type -eq 'A' } | ForEach-Object { [string]$_.IPAddress })
    $r.ips = $ips
    if ($ips) {
      $c = $null; $ssl = $null
      try {
        $c = New-Object Net.Sockets.TcpClient
        if (-not $c.ConnectAsync($ips[0], 443).Wait(5000)) { throw 'no answer' }
        $c.ReceiveTimeout = 5000; $c.SendTimeout = 5000
        $cap = @{}
        $cb = { param($s, $cert, $chain, $errors) $cap.errors = [string]$errors; $true }.GetNewClosure()
        $ssl = New-Object Net.Security.SslStream ($c.GetStream(), $false, [Net.Security.RemoteCertificateValidationCallback]$cb)
        $ssl.AuthenticateAsClient($h)   # asks for $h by name at the address DNS gave
        $r.errors = $cap.errors
      } catch { $r.error = if ($_.Exception.InnerException) { $_.Exception.InnerException.Message } else { $_.Exception.Message } }
      finally { if ($ssl) { $ssl.Dispose() }; if ($c) { $c.Close() } }
    }
    $out.sites += , $r
  }
  $nx = 'hw-check-' + -join ((1..10) | ForEach-Object { '{0:x}' -f (Get-Random -Maximum 16) }) + '.example.com'
  $out.nxName = $nx
  $out.nxIps = @(Resolve-DnsName -Name $nx -Type A -DnsOnly -NoHostsFile -QuickTimeout | Where-Object { $_.Type -eq 'A' } | ForEach-Object { [string]$_.IPAddress })
  # DNS rebinding protection: nip.io is a public test service whose names
  # point at the address written in them. A public address (the control)
  # should come through; a home address should be blocked by the router.
  $a4 = { param($n) @(Resolve-DnsName -Name $n -Type A -DnsOnly -NoHostsFile -QuickTimeout | Where-Object { $_.Type -eq 'A' } | ForEach-Object { [string]$_.IPAddress }) }
  $out.rbCtl = & $a4 '1.1.1.1.nip.io'
  $out.rbPriv = @(& $a4 '192.168.1.1.nip.io') + @(& $a4 '10.0.0.1.nip.io')
  $hostsPath = Join-Path $env:SystemRoot 'System32\drivers\etc\hosts'
  foreach ($l in @(Get-Content $hostsPath)) {
    $t = ($l -replace '#.*$', '').Trim()
    if (-not $t) { continue }
    $parts = @($t -split '\s+')
    if ($parts.Count -lt 2) { continue }
    foreach ($n in $parts[1..($parts.Count - 1)]) { if ($n -and $n -notmatch '^(localhost|localhost\.localdomain|ip6-.*)$') { $out.hosts += "$n -> $($parts[0])" } }
  }
  $out
}

# Internet exposure: this network's internet address (from ipify.org), then
# what Shodan's InternetDB has seen open on it. Sends that address to both.
$ExposeScript = {
  $ErrorActionPreference = 'Stop'
  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
  $out = @{}
  try { $out.ip = [string](Invoke-RestMethod 'https://api.ipify.org?format=json' -TimeoutSec 10).ip }
  catch { $out.error = "couldn't find this network's internet address"; return $out }
  try {
    $j = Invoke-RestMethod "https://internetdb.shodan.io/$($out.ip)" -TimeoutSec 15
    $out.ports = @($j.ports); $out.vulns = @($j.vulns); $out.tags = @($j.tags); $out.hostnames = @($j.hostnames); $out.cpes = @($j.cpes)
  } catch {
    $code = 0; try { $code = [int]$_.Exception.Response.StatusCode } catch {}
    if ($code -eq 404) { $out.none = $true } else { $out.error = "Shodan didn't answer ($($_.Exception.Message))" }
  }
  # IPv6: here every device has its own public address. Look up the one sites
  # see for this PC (it usually changes every day or so for privacy).
  $has6 = $false
  try { $has6 = @(Get-NetIPAddress -AddressFamily IPv6 -ErrorAction Stop | Where-Object { [string]$_.IPAddress -match '^[23]' -and "$($_.AddressState)" -eq 'Preferred' }).Count -gt 0 } catch {}
  $out.has6 = $has6
  if ($has6) {
    try { $out.ip6 = [string](Invoke-RestMethod 'https://api6.ipify.org?format=json' -TimeoutSec 8).ip } catch {}
    if ($out.ip6) {
      try {
        $j6 = Invoke-RestMethod "https://internetdb.shodan.io/$($out.ip6)" -TimeoutSec 15
        $out.ports6 = @($j6.ports); $out.vulns6 = @($j6.vulns)
      } catch {
        $code = 0; try { $code = [int]$_.Exception.Response.StatusCode } catch {}
        if ($code -eq 404) { $out.none6 = $true } else { $out.error6 = $true }
      }
    }
  }
  $out
}

# VPN check: is a VPN tunnel up, what goes through it, and does anything leak
# around it (IPv6, DNS)? Reads this PC's adapters and routes; asks ipify.org
# for the addresses sites see; looks up one Google test name whose answer is
# the address of the DNS server that asked for it.
$VpnScript = {
  $ErrorActionPreference = 'SilentlyContinue'
  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
  $out = @{ tunnels = @() }
  $pat = 'WireGuard|Wintun|TAP-Windows|OpenVPN|Tailscale|ZeroTier|NordLynx|Mullvad|ProtonVPN|AnyConnect|GlobalProtect|PANGP|Fortinet|Juniper|VPN'
  $ras = @(Get-VpnConnection | Where-Object { "$($_.ConnectionStatus)" -eq 'Connected' } | ForEach-Object { [string]$_.Name })
  foreach ($a in @(Get-NetAdapter | Where-Object { "$($_.Status)" -eq 'Up' })) {
    if ("$($a.InterfaceDescription) $($a.Name)" -notmatch $pat -and $ras -notcontains [string]$a.Name) { continue }
    $t = @{ name = [string]$a.Name; desc = [string]$a.InterfaceDescription; idx = [int]$a.ifIndex }
    $t.ip = [string](@(Get-NetIPAddress -InterfaceIndex $a.ifIndex -AddressFamily IPv4 | ForEach-Object { [string]$_.IPAddress }) | Select-Object -First 1)
    $t.routes = @(Get-NetRoute -InterfaceIndex $a.ifIndex | ForEach-Object { [string]$_.DestinationPrefix } |
        Where-Object { $_ -notmatch '^(224\.|255\.|ff00:|fe80:)|/32$|/128$' } | Select-Object -Unique)
    $t.dns = @((Get-DnsClientServerAddress -InterfaceIndex $a.ifIndex).ServerAddresses | Where-Object { $_ })
    $out.tunnels += , $t
  }
  $v4 = Find-NetRoute -RemoteIPAddress 1.1.1.1 | Where-Object { $_.InterfaceIndex } | Select-Object -First 1
  $out.v4if = [int]$v4.InterfaceIndex
  $out.v4name = [string](Get-NetAdapter -InterfaceIndex $out.v4if).Name
  $v6 = Find-NetRoute -RemoteIPAddress 2606:4700:4700::1111 | Where-Object { $_.InterfaceIndex -and $_.NextHop } | Select-Object -First 1
  $out.v6if = if ($v6) { [int]$v6.InterfaceIndex } else { 0 }
  if ($out.v6if) { $out.v6name = [string](Get-NetAdapter -InterfaceIndex $out.v6if).Name }
  $out.dns = @((Get-DnsClientServerAddress -InterfaceIndex $out.v4if).ServerAddresses | Where-Object { $_ })
  try { $out.pub4 = [string](Invoke-RestMethod 'https://api.ipify.org?format=json' -TimeoutSec 8).ip } catch {}
  if ($out.v6if) { try { $out.pub6 = [string](Invoke-RestMethod 'https://api6.ipify.org?format=json' -TimeoutSec 8).ip } catch {} }
  $txt = Resolve-DnsName -Name 'o-o.myaddr.l.google.com' -Type TXT -DnsOnly -QuickTimeout
  $out.resolver = [string](@($txt | Where-Object { $_.Type -eq 'TXT' } | ForEach-Object { $_.Strings } | Where-Object { $_ -match '^[0-9a-fA-F.:]+$' }) | Select-Object -First 1)
  $out
}

# Background checks run in a few shared, long-lived runspaces. A fresh runspace per
# check (about 300 an hour: the network and Connections checks every 30 s, PC watch
# every minute) leaked about 40 KB of native memory each in Windows PowerShell 5.1,
# which garbage collection never gets back: the companion grew some 15 MB an hour.
# Measured: 300 fresh runspaces +10 MB and still rising, the same work in a pool flat.
# Each check runs in its own local scope (AddScript's useLocalScope), so nothing one
# run sets is left over for the next.
$BgPool = $null
$BgStopping = New-Object 'Collections.Generic.List[object]'   # abandoned checks, disposed once they have stopped

function Get-BgPool {
  if (-not $script:BgPool -or [string]$script:BgPool.RunspacePoolStateInfo.State -ne 'Opened') {
    if ($script:BgPool) { try { $script:BgPool.Dispose() } catch {} }
    $p = [runspacefactory]::CreateRunspacePool(1, 6)   # up to 6 checks at once; more wait their turn
    $p.Open()
    $script:BgPool = $p
  }
  $script:BgPool
}

function Start-Bg([string]$Name, [scriptblock]$Script, [object[]]$ArgList) {
  if ($Bg[$Name]) { return $false }
  for ($i = $BgStopping.Count - 1; $i -ge 0; $i--) {   # tidy up abandoned checks that have stopped by now
    $old = $BgStopping[$i]
    if ([string]$old.InvocationStateInfo.State -notin 'Running', 'Stopping') { try { $old.Dispose() } catch {}; $BgStopping.RemoveAt($i) }
  }
  $ps = [powershell]::Create()
  $ps.RunspacePool = Get-BgPool
  $null = $ps.AddScript($Script.ToString(), $true)
  foreach ($a in $ArgList) { $null = $ps.AddArgument($a) }
  $Bg[$Name] = @{ ps = $ps; handle = $ps.BeginInvoke(); started = (Get-Ms) }
  $true
}

function Receive-Bg([string]$Name, [long]$TimeoutMs) {
  # The finished job's output (an array, maybe empty), or $null while it runs.
  $j = $Bg[$Name]
  if (-not $j) { return $null }
  if (-not $j.handle.IsCompleted) {
    if ((Get-Ms) - $j.started -lt $TimeoutMs) { return $null }
    Write-HwLog "The $Name check took over $([int]($TimeoutMs / 1000)) s; abandoned it." -Key "bg-slow-$Name"
    try { $null = $j.ps.BeginStop($null, $null) } catch {}
    $BgStopping.Add($j.ps)   # disposed once it has stopped (Start-Bg): it used to be left in memory for good
    $Bg[$Name] = $null
    return , @()
  }
  $Bg[$Name] = $null
  try { return , @($j.ps.EndInvoke($j.handle)) }
  catch { Write-HwLog "The $Name check failed: $($_.Exception.Message)" -Key "bg-$Name"; return , @() }
  finally { try { $j.ps.Dispose() } catch {} }
}

function ConvertTo-Hashtable($o) {
  if ($null -eq $o) { return $null }
  if ($o -is [Management.Automation.PSCustomObject]) {
    $h = @{}; foreach ($p in $o.PSObject.Properties) { $h[$p.Name] = ConvertTo-Hashtable $p.Value }; return $h
  }
  if ($o -is [Collections.IEnumerable] -and $o -isnot [string]) { return , @(foreach ($x in $o) { ConvertTo-Hashtable $x }) }
  $o
}

function Read-NetStore {
  $script:NetStoreLoaded = $true
  try {
    if ([IO.File]::Exists($NetStorePath)) {
      $h = ConvertTo-Hashtable (ConvertFrom-Json ([IO.File]::ReadAllText($NetStorePath, $Utf8)))
      if ($h -is [hashtable]) { $script:NetStore = $h }
    }
  } catch { Write-HwLog "Reading networks.json: $($_.Exception.Message)" -Key 'netstore' }
}

function Save-NetStore {
  try { [IO.File]::WriteAllText($NetStorePath, (ConvertTo-Json $NetStore -Depth 6), $Utf8) }
  catch { Write-HwLog "Writing networks.json: $($_.Exception.Message)" -Key 'netstore-w' }
}

function Get-ShortHash([string]$s) {
  $md5 = [Security.Cryptography.MD5]::Create()
  try { -join ($md5.ComputeHash($Utf8.GetBytes($s))[0..3] | ForEach-Object { $_.ToString('x2') }) } finally { $md5.Dispose() }
}

function Update-NetInfo($r) {
  # Compare with what this network looked like before: a changed router
  # hardware address or DNS servers can mean someone is redirecting traffic.
  if (-not $NetStoreLoaded) { Read-NetStore }
  if ($r.full) { $S.sec = $r } elseif ($S.sec) { foreach ($k in $FullCheckKeys) { $r[$k] = $S.sec[$k] }; $r.full = $true }
  $r.dnsText = (@($r.dns) -join ', ')
  $r.key = ''
  if ($r.gw) { $r.key = "$(if ($r.ssid) { $r.ssid } else { 'wired' })|$($r.gw)" }
  $r.keyHash = if ($r.key) { Get-ShortHash $r.key } else { '' }
  $r.gwChanged = $false; $r.dnsChanged = $false; $r.trusted = $false
  if ($r.key) {
    $e = $NetStore[$r.key]
    if (-not $e) {
      $e = @{ gwmac = $r.gwmac; dns = $r.dnsText; first = (Get-UnixMs); devices = @{} }
      $NetStore[$r.key] = $e; Save-NetStore
    } else {
      if (-not $e.gwmac -and $r.gwmac) { $e.gwmac = $r.gwmac; Save-NetStore }
      if (-not $e.dns -and $r.dnsText) { $e.dns = $r.dnsText; Save-NetStore }
      $r.gwChanged = [bool]($e.gwmac -and $r.gwmac -and $e.gwmac -ne $r.gwmac)
      $r.dnsChanged = [bool]($e.dns -and $r.dnsText -and $e.dns -ne $r.dnsText)
    }
    $r.trusted = [bool]($e.trustedMac -and $e.trustedMac -eq $r.gwmac)
    if ($r.gwChanged) { Write-HwLog "Router hardware address changed on $($r.key): was $($e.gwmac), now $($r.gwmac)." -Key "gw-$($r.key)" }
    if ($r.dnsChanged) { Write-HwLog "DNS servers changed on $($r.key): were $($e.dns), now $($r.dnsText)." -Key "dns-$($r.key)" }
    # The IPv6 router's hardware address, remembered like the IPv4 router's.
    $r.v6macs = @($r.v6gw | ForEach-Object { $_[1] } | Where-Object { $_ } | Select-Object -Unique)
    $r.v6mac = if ($r.v6macs.Count) { $r.v6macs[0] } else { '' }
    if (-not $e.v6mac -and $r.v6mac -and $r.v6macs.Count -eq 1) { $e.v6mac = $r.v6mac; Save-NetStore }
    $r.v6Changed = [bool]($e.v6mac -and $r.v6macs.Count -and $r.v6macs -notcontains $e.v6mac)
    if ($r.v6Changed) { Write-HwLog "IPv6 router changed on $($r.key): was $($e.v6mac), now $($r.v6macs -join ', ')." -Key "v6-$($r.key)" }
    # Each change goes to the board's Security log once (until it's accepted).
    if (-not ($e.logged -is [hashtable])) { $e.logged = @{} }
    $where = if ($r.ssid) { "`"$($r.ssid)`"" } else { 'the wired network' }
    foreach ($c in @(
        , @($r.gwChanged, "gw $($r.gwmac)", 3, "Router hardware address CHANGED on ${where}: now $($r.gwmac). A new router, or someone intercepting traffic (ARP spoofing).")
        , @($r.dnsChanged, "dns $($r.dnsText)", 2, "DNS servers CHANGED on ${where}: now $(Limit-Text $r.dnsText 40). Expected, or something redirecting web traffic.")
        , @($r.v6Changed, "v6 $($r.v6macs -join ',')", 3, "IPv6 router CHANGED on ${where}: now $(Limit-Text ($r.v6macs -join ', ') 40). New router, or a rogue one."))) {
      if ($c[0] -and -not $e.logged[$c[1]]) { $e.logged[$c[1]] = 1; Save-NetStore; Add-SecEvent $c[2] 'network' $c[3] }
    }
    if ($r.trusted) { Update-DeviceWatch $r $e }
  }
  $r.pending = if ($r.key -and $r.trusted -and $NetStore[$r.key].pending -is [hashtable]) { $NetStore[$r.key].pending.Count } else { 0 }
  # Share Claude sessions with your other PCs here? Only on a home network:
  # one Windows calls Private, or one you confirmed as yours on the board.
  $r.share = [bool]($r.gw -and $r.ip -and $r.prefix -and ($r.cat -eq 'Private' -or $r.trusted))
  if ($r.share -ne [bool]$NetInfo.share -or @($r.peerIps).Count -ne @($NetInfo.peerIps).Count) {
    Write-HwLog ("Sharing Claude sessions with other PCs: " + $(if ($r.share) { "on this network ($($r.key))" } else { 'not on this network' }) +
      $(if (@($r.peerIps).Count) { "; WireGuard peers $(@($r.peerIps) -join ', ')" } else { '' }) +
      $(if (-not $r.peerRule) { '; no firewall rule yet (run companion\allow-peers.ps1), so nothing can arrive' } else { '' })) -Always
  }
  $script:NetInfo = $r
  Send-NetLines
}

function Update-DeviceWatch($r, $e) {
  # New devices on your network, noticed without sending anything: the PC's
  # neighbour tables and the announcements the listener heard. Known = found by
  # a LAN scan, accepted on the board, or seen in the first 10 minutes of
  # watching this network (learning what's normal). The rest wait in
  # "pending" until you accept them (PC security, hold the lower button).
  if (-not ($e.devices -is [hashtable])) { $e.devices = @{} }
  if (-not ($e.pending -is [hashtable])) { $e.pending = @{} }
  $now = Get-UnixMs
  $changed = $false
  if (-not $e.watchFrom) { $e.watchFrom = $now; $changed = $true }
  $learning = $now - [long]$e.watchFrom -lt 600000
  $routerMacs = @($r.gwmac) + @($r.v6macs) | Where-Object { $_ }
  $seen = @{}   # id (hardware address, or "ip:" + address) -> @{ mac; ip; name; kind }
  foreach ($p in @($r.neigh)) {
    $ip = [string]$p[0]; $mac = [string]$p[1]
    if (-not $mac -or $mac -eq $r.mymac -or $routerMacs -contains $mac) { continue }
    if (-not $seen[$mac]) { $seen[$mac] = @{ mac = $mac; ip = ''; ip6 = @() } }
    if ($ip -match '^\d+\.\d+\.\d+\.\d+$') { $seen[$mac].ip = $ip } else { $seen[$mac].ip6 += $ip }
  }
  $nowMs = Get-Ms
  foreach ($ip in @($Watch.heard.Keys)) {
    $h = $Watch.heard[$ip]
    if ($nowMs - $h.at -gt 600000) { $Watch.heard.Remove($ip); continue }   # not heard for 10 minutes
    if ($ip -eq $r.ip -or $ip -eq $r.gw) { continue }
    $hit = @($seen.Values | Where-Object { $_.ip -eq $ip -or $_.ip6 -contains $ip }) | Select-Object -First 1
    if ($hit) { if ($h.name) { $hit.name = $h.name }; if ($h.kind) { $hit.kind = $h.kind }; continue }
    if ($ip -notmatch '^\d+\.\d+\.\d+\.\d+$') { continue }   # IPv6 alone can't tell devices apart well
    $seen["ip:$ip"] = @{ mac = ''; ip = $ip; name = $h.name; kind = $h.kind }
  }
  # Heard by name first, hardware address learned later: keep its first-noticed time, don't alert twice.
  $carry = @{}
  foreach ($pk in @($e.pending.Keys | Where-Object { $_ -like 'ip:*' })) {
    $pip = $pk.Substring(3)
    if (@($seen.Values | Where-Object { $_.mac -and $_.ip -eq $pip }).Count) { $carry[$pip] = $e.pending[$pk].first; $e.pending.Remove($pk); $changed = $true }
  }
  foreach ($kv in $seen.GetEnumerator()) {
    $id = $kv.Key; $d = $kv.Value
    $known = $e.devices.ContainsKey($id)
    if (-not $known) {
      foreach ($k in $e.devices.Values) {
        if ((-not $d.mac -and $d.ip -and $k.ip -eq $d.ip) -or ($d.name -and $k.name -eq $d.name)) { $known = $true; break }
      }
    }
    if ($known) { continue }
    if ($learning) {
      $e.devices[$id] = @{ first = $now; last = $now; ip = $d.ip; name = $d.name; kind = $d.kind; how = 'watch' }
      $changed = $true; continue
    }
    $pd = $e.pending[$id]
    if (-not $pd) {
      $first = if ($d.ip -and $carry[$d.ip]) { $carry[$d.ip] } else { $now }
      $pd = @{ first = $first; mac = $d.mac }
      $e.pending[$id] = $pd; $changed = $true
      if (-not ($d.ip -and $carry[$d.ip])) {
        $S.pendSeq++
        $what = @($d.name, $d.kind) | Where-Object { $_ } | Select-Object -Unique | ForEach-Object { Limit-Text $_ 24 }
        if (-not $what -and $d.mac) { $what = @(Get-Maker $d.mac) | Where-Object { $_ } }   # at least who made it
        Add-SecEvent 2 'network' "New device on $(if ($r.ssid) { '"' + (Limit-Text $r.ssid 24) + '"' } else { 'the wired network' }): $($d.ip)$(if ($what) { ' (' + ($what -join ', ') + ')' })$(if ($d.mac) { ' ' + $d.mac })"
      }
      Write-HwLog "New device noticed on $($r.key): $($d.ip) $($d.mac) $($d.name) $($d.kind)" -Always
    }
    foreach ($f in 'ip', 'name', 'kind') { if ($d[$f] -and $pd[$f] -ne $d[$f]) { $pd[$f] = $d[$f]; $changed = $true } }
  }
  if ($changed) { Save-NetStore }
}

function New-WatchSocket([int]$Port, [string]$Group, [Net.IPAddress]$Local) {
  # Receive-only: bound beside Windows' own listener, joined to the group on this network's adapter.
  $u = New-Object Net.Sockets.UdpClient
  $u.ExclusiveAddressUse = $false
  $u.Client.SetSocketOption([Net.Sockets.SocketOptionLevel]::Socket, [Net.Sockets.SocketOptionName]::ReuseAddress, $true)
  $u.Client.Bind((New-Object Net.IPEndPoint ([Net.IPAddress]::Any), $Port))
  $u.JoinMulticastGroup([Net.IPAddress]::Parse($Group), $Local)
  $u
}

$MdnsKinds = @{ '_googlecast._tcp' = 'Chromecast'; '_airplay._tcp' = 'AirPlay'; '_raop._tcp' = 'AirPlay speaker'
  '_companion-link._tcp' = 'Apple device'; '_ipp._tcp' = 'printer'; '_printer._tcp' = 'printer'; '_pdl-datastream._tcp' = 'printer'
  '_hap._tcp' = 'HomeKit'; '_spotify-connect._tcp' = 'speaker'; '_sonos._tcp' = 'Sonos'; '_amzn-wplay._tcp' = 'Amazon device'
  '_smb._tcp' = 'file sharing'; '_matter._tcp' = 'Matter'; '_workstation._tcp' = 'computer'; '_apple-mobdev2._tcp' = 'iPhone/iPad'
  '_androidtvremote2._tcp' = 'Android TV'; '_meshcop._udp' = 'Thread router'; '_homekit._tcp' = 'HomeKit' }

function Read-DnsName([byte[]]$B, [int]$P) {
  # A DNS name at $P, following compression pointers: @(name, position after it).
  $labels = New-Object Collections.Generic.List[string]; $next = -1; $guard = 0
  while ($P -lt $B.Length -and $guard++ -lt 64) {
    $l = [int]$B[$P]
    if ($l -eq 0) { $P++; break }
    if (($l -band 0xC0) -eq 0xC0) { if ($P + 1 -ge $B.Length) { break }; if ($next -lt 0) { $next = $P + 2 }; $P = (($l -band 0x3F) -shl 8) -bor $B[$P + 1]; continue }
    if ($P + 1 + $l -gt $B.Length) { break }
    $labels.Add([Text.Encoding]::UTF8.GetString($B, $P + 1, $l)); $P += 1 + $l
  }
  if ($next -lt 0) { $next = $P }
  , @(($labels -join '.'), $next)
}

function Read-MdnsInfo([byte[]]$B) {
  # What an mDNS packet says about its sender: a friendly name and a kind.
  $o = @{ name = ''; kind = ''; host = '' }
  if ($B.Length -lt 12) { return $o }
  $qd = ($B[4] -shl 8) -bor $B[5]
  $rr = (($B[6] -shl 8) -bor $B[7]) + (($B[8] -shl 8) -bor $B[9]) + (($B[10] -shl 8) -bor $B[11])
  $p = 12
  for ($i = 0; $i -lt $qd -and $p -lt $B.Length; $i++) { $p = (Read-DnsName $B $p)[1] + 4 }
  for ($i = 0; $i -lt $rr -and $p + 10 -le $B.Length; $i++) {
    $x = Read-DnsName $B $p; $owner = $x[0]; $p = $x[1]
    if ($p + 10 -gt $B.Length) { break }
    $type = ($B[$p] -shl 8) -bor $B[$p + 1]; $len = ($B[$p + 8] -shl 8) -bor $B[$p + 9]; $d = $p + 10; $p = $d + $len
    if ($p -gt $B.Length) { break }
    if ($type -eq 1 -or $type -eq 28) { if (-not $o.host -and $owner -match '^([^.]+)\.local$') { $o.host = $Matches[1] } }
    elseif ($type -eq 12) {
      $svc = $owner -replace '\.local$', ''
      if ($MdnsKinds.ContainsKey($svc)) {
        if (-not $o.kind) { $o.kind = $MdnsKinds[$svc] }
        if (-not $o.name) { $o.name = ((Read-DnsName $B $d)[0]) -replace '\._[^.]+\._(tcp|udp)\.local$', '' }
      }
    } elseif ($type -eq 16) {
      $q = $d
      while ($q -lt $d + $len) {
        $l = [int]$B[$q]; if ($q + 1 + $l -gt $B.Length) { break }
        $t = [Text.Encoding]::UTF8.GetString($B, $q + 1, $l); $q += 1 + $l
        if ($t -match '^fn=(.+)') { $o.name = $Matches[1] }
        elseif (-not $o.kind -and $t -match '^(md|model)=(.+)') { $o.kind = $Matches[2] }
      }
    }
  }
  if (-not $o.name) { $o.name = $o.host }
  $o
}

function Update-Listen {
  # Hear the announcements devices multicast anyway (mDNS, SSDP) to notice who
  # is on the network without asking anyone. Only on a network you confirmed
  # as yours; Windows Firewall must let them in (allow-peers.ps1 adds that).
  $n = $NetInfo
  $key = if ($n -and $n.trusted -and $n.ip) { $n.key } else { '' }
  if ($key -ne $Watch.key) {
    foreach ($u in $Watch.m, $Watch.s) { if ($u) { try { $u.Close() } catch {} } }
    $Watch.m = $null; $Watch.s = $null; $Watch.failed = $false; $Watch.heard = @{}; $Watch.packets = 0L
    $Watch.key = $key; $Watch.since = Get-Ms
  }
  if (-not $key) { return }
  if (-not $Watch.m -and -not $Watch.failed) {
    try {
      $local = [Net.IPAddress]::Parse($n.ip)
      $Watch.m = New-WatchSocket 5353 '224.0.0.251' $local
      $Watch.s = New-WatchSocket 1900 '239.255.255.250' $local
      Write-HwLog "Listening for device announcements on $key (receive only)." -Always
    } catch { $Watch.failed = $true; Write-HwLog "Can't listen for device announcements: $($_.Exception.Message)" -Key 'watch' }
  }
  foreach ($u in $Watch.m, $Watch.s) {
    if (-not $u) { continue }
    for ($k = 0; $k -lt 40 -and $u.Available -gt 0; $k++) {
      $from = New-Object Net.IPEndPoint ([Net.IPAddress]::Any), 0
      try { $data = $u.Receive([ref]$from) } catch { break }
      $Watch.packets++
      $ip = [string]$from.Address
      if ($ip -eq $n.ip) { continue }
      $h = $Watch.heard[$ip]
      if (-not $h) { if ($Watch.heard.Count -ge 256) { continue }; $h = @{ name = ''; kind = '' }; $Watch.heard[$ip] = $h }
      $h.at = Get-Ms
      if ($u -eq $Watch.m) {
        try { $i = Read-MdnsInfo $data } catch { continue }
        if ($i.name -and -not $h.name) { $h.name = Limit-Text $i.name 32 }
        if ($i.kind -and -not $h.kind) { $h.kind = Limit-Text $i.kind 20 }
      } elseif (-not $h.kind) {
        $t = [Text.Encoding]::ASCII.GetString($data)
        if ($t -match '(?im)^SERVER:\s*(.+?)\s*$') { $h.kind = Limit-Text (($Matches[1] -split '\s+')[-1] -replace '/.*$', '') 20 }
      }
    }
  }
}

function Get-PcxFindings($r) {
  # The PC security page's extra findings, worded here: Windows hardening,
  # saved WiFi networks, IPv6, new devices. Marks: 1 ok, 2 warning, 3 problem, 4 note.
  $f = New-Object Collections.Generic.List[object]
  $pub = $r.cat -eq 'Public'
  $e = if ($r.key) { $NetStore[$r.key] } else { $null }
  # What appeared on this PC, then new devices on the network: they need an answer.
  if ($PcWatch) {
    $pp = @($PcWatch.pending.Values | Sort-Object { [long]$_.first })
    foreach ($p in ($pp | Select-Object -First 6)) {
      $f.Add(@([int]$p.mark, "NEW ON THIS PC since $(Format-LocalTime ([long]$p.first) 'ddd HH:mm'): $($p.text)"))
    }
    if ($pp.Count -gt 6) { $f.Add(@(2, "NEW ON THIS PC: $($pp.Count - 6) more.")) }
    if ($pp.Count) { $f.Add(@(4, 'Yours (you installed or plugged it in)? Hold the lower button to accept what''s new on this PC.')) }
    elseif ($PcWatch.seeded.Count -ge 3) {
      $f.Add(@(1, 'Nothing new on this PC: startup programs, scheduled tasks, services, admins, root certificates, devices that can type.'))
    }
  }
  if ($r.trusted -and $e) {
    $pend = @(if ($e.pending -is [hashtable]) { $e.pending.Values | Sort-Object { [long]$_.first } })
    foreach ($p in ($pend | Select-Object -First 6)) {
      $at = [DateTimeOffset]::FromUnixTimeMilliseconds([long]$p.first).LocalDateTime.ToString('ddd HH:mm', $Inv)
      $what = @($p.name, $p.kind) | Where-Object { $_ } | Select-Object -Unique | ForEach-Object { Limit-Text $_ 24 }
      $f.Add(@(2, "NEW DEVICE on your network: $($p.ip)$(if ($what) { ' (' + ($what -join ', ') + ')' })$(if ($p.mac) { ' ' + $p.mac }), since $at. Yours or a guest's? Hold the lower button to accept."))
    }
    if ($pend.Count -gt 6) { $f.Add(@(2, "$($pend.Count - 6) more new devices; hold the lower button to accept them all.")) }
    if ($pend.Count) { $f.Add(@(4, "A device you don't know? Change your WiFi password, and check the router's list of connected devices.")) }
    $nKnown = if ($e.devices -is [hashtable]) { $e.devices.Count } else { 0 }
    $learnUntil = [long]$e.watchFrom + 600000
    if ((Get-UnixMs) -lt $learnUntil) {
      $f.Add(@(4, "New-device watch: learning which devices normally use this network until $([DateTimeOffset]::FromUnixTimeMilliseconds($learnUntil).LocalDateTime.ToString('HH:mm', $Inv)) ($nKnown so far)."))
    } elseif (-not $pend.Count) {
      $f.Add(@(1, "No unknown devices noticed ($nKnown known). Watching what this PC hears, without sending anything."))
    }
    $quiet = $Watch.key -eq $r.key -and $Watch.packets -eq 0 -and (Get-Ms) - $Watch.since -gt 600000
    if ($Watch.failed -or $quiet) {
      $f.Add(@(4, "Device announcements aren't reaching the companion (Windows Firewall?), so it only notices devices this PC talks to. Run companion\allow-peers.ps1 once (it asks for admin) to let them in."))
    }
  } elseif ($r.key -and -not $pub) {
    $f.Add(@(4, 'New-device alerts start once you confirm this network as yours (run LAN devices once, at home).'))
  }
  # IPv6 router
  $v6macs = @($r.v6macs | Where-Object { $_ })
  if ($r.v6Changed) {
    $f.Add(@(3, "The IPv6 router CHANGED since last time (now $($v6macs -join ', ')). New router? Hold the lower button. If not, a device may be posing as your router for IPv6 to read your traffic."))
  } elseif ($v6macs.Count -gt 1) {
    $f.Add(@(2, "$($v6macs.Count) devices announce themselves as the IPv6 router here ($($v6macs -join ', ')). Normal with two routers (a provider box plus your own); otherwise one may be a rogue router."))
  } elseif ($v6macs.Count -eq 1 -and $r.gwmac -and -not (Test-SameDevice $v6macs[0] $r.gwmac)) {
    $f.Add(@(2, "The IPv6 router ($($v6macs[0])) is a different device than the IPv4 router ($($r.gwmac)). Normal if your provider's box handles IPv6; otherwise a device may be posing as the router."))
  } elseif ($v6macs.Count -eq 1) {
    $f.Add(@(1, 'IPv6 router is the same device as the IPv4 router'))
  }
  if ($r.v6pub) {
    $f.Add(@(4, 'This PC has a public IPv6 address here. With IPv6 every device gets its own, so the router''s IPv6 firewall is what keeps them unreachable from the internet: check it''s on in the router.'))
  }
  if (-not $r.full) { return , $f }
  # Windows hardening
  if ($r.smb1 -eq 1) { $f.Add(@(3, 'SMBv1 file sharing is ON: the old protocol WannaCry spread through. Turn it off: Windows Features, untick "SMB 1.0/CIFS File Sharing Support".')) }
  elseif ($r.smb1c -eq 1) { $f.Add(@(2, 'The old SMBv1 client is installed: this PC can still speak the protocol WannaCry spread through. Untick "SMB 1.0/CIFS File Sharing Support" in Windows Features.')) }
  elseif ($r.smb1 -eq 0) { $f.Add(@(1, 'SMBv1 (old, attackable file sharing) is off')) }
  $names = @(); if ($r.llmnr -eq 1) { $names += 'LLMNR' }; if ($r.netbios -eq 1) { $names += 'NetBIOS' }
  if ($names) {
    $f.Add(@($(if ($pub) { 2 } else { 4 }), "Windows answers $($names -join '/') lookups (its default): on a shared network another device can answer instead and catch a scrambled copy of your password.$(if ($pub) { ' Matters on Public networks like this one.' } else { ' Matters on public WiFi, not much at home.' })"))
  } elseif ($r.llmnr -eq 0) { $f.Add(@(1, 'LLMNR and NetBIOS name answering are off')) }
  if ($r.rdp -eq 1) { $f.Add(@(2, 'Remote Desktop is ON: others on the network can try to log in to this PC. Turn it off in Settings > System > Remote Desktop if you don''t use it.')) }
  switch ([int]$r.bitlocker) {
    { $_ -in 1, 3, 6 } { $f.Add(@(1, "Drive $env:SystemDrive is encrypted (BitLocker / device encryption)")) }
    2 { $f.Add(@(2, "Drive $env:SystemDrive isn't encrypted: whoever takes this PC can read its files. Turn on Device encryption or BitLocker (Settings > Privacy & security).")) }
    4 { $f.Add(@(2, "Drive $env:SystemDrive is being decrypted.")) }
    5 { $f.Add(@(2, "BitLocker on drive $env:SystemDrive is suspended: the disk can be read without the key until it's resumed.")) }
  }
  if ($r.secboot -eq 1) { $f.Add(@(1, 'Secure Boot on')) }
  elseif ($r.secboot -eq 0) { $f.Add(@(2, 'Secure Boot is OFF: malware that starts before Windows can hide from antivirus. Turn it on in the PC''s UEFI (BIOS) settings.')) }
  if (@($r.sharePub).Count) {
    $f.Add(@($(if ($pub) { 3 } else { 2 }), "$(@($r.sharePub) -join ' and ') allowed on Public networks: on public WiFi others can find and reach this PC. Turn it off for Public (Windows Security > Firewall > Allow an app)."))
  }
  # Saved WiFi networks
  $wl = @($r.wlans | Where-Object { $_ })
  if ($wl.Count) {
    $open = @($wl | Where-Object { @($_.auth) -contains 'Open' -and -not (@($_.cipher) -contains 'WEP') })
    $openAuto = @($open | Where-Object { $_.auto })
    $wep = @($wl | Where-Object { @($_.cipher) -contains 'WEP' -or @($_.auth) -contains 'Shared' })
    $list = { param($nets) $t = @($nets | Select-Object -First 3 | ForEach-Object { '"' + (Limit-Text $_.name 20) + '"' }) -join ', '; if (@($nets).Count -gt 3) { $t += ' ...' }; $t }
    if ($openAuto.Count) {
      $f.Add(@(2, "Joins $($openAuto.Count) open WiFi network$(if ($openAuto.Count -ne 1) { 's' }) by itself: $(& $list $openAuto). A fake hotspot with that name catches this PC: forget them or set them to connect manually."))
    }
    $openMan = @($open | Where-Object { -not $_.auto })
    if ($openMan.Count) { $f.Add(@(4, "Remembers $($openMan.Count) open network$(if ($openMan.Count -ne 1) { 's' }), joined only when you choose: $(& $list $openMan).")) }
    if ($wep.Count) { $f.Add(@(2, "Remembers WEP network$(if ($wep.Count -ne 1) { 's' }) $(& $list $wep): WEP is broken; forget them.")) }
    if (-not $open.Count -and -not $wep.Count) { $f.Add(@(1, "$($wl.Count) saved WiFi network$(if ($wl.Count -ne 1) { 's' }), all with passwords")) }
    # "Connect even if not broadcasting": the PC calls that name out everywhere it goes.
    $hid = @($wl | Where-Object { $_.hidden })
    $hl = @($hid | Select-Object -First 2 | ForEach-Object { '"' + (Limit-Text $_.name 18) + '"' }) -join ', '
    if ($hid.Count) { $f.Add(@(2, "$hl$(if ($hid.Count -gt 2) { ' ...' }) set to connect even when not broadcasting: this PC calls the name out everywhere it goes. Untick that unless the network is really hidden.")) }
    else { $f.Add(@(1, 'No saved network makes this PC call its name out (none set to connect when not broadcasting).')) }
  }
  # Windows privacy
  $pv = $r.privacy
  if ($pv -is [hashtable]) {
    $good = @()
    switch ([int]$(if ($null -ne $pv.telemetry) { $pv.telemetry } else { -1 })) {
      3 { $f.Add(@(4, 'Windows sends optional diagnostic data (apps used, sites visited) to Microsoft. Turn it off: Settings > Privacy & security > Diagnostics & feedback.')) }
      { $_ -in 0, 1 } { $good += 'required diagnostics only' }
    }
    if ($pv.adId -eq 1) { $f.Add(@(4, 'The advertising ID is on: apps can follow you across apps for ads. Turn it off: Settings > Privacy & security > General.')) }
    elseif ($pv.adId -eq 0) { $good += 'advertising ID off' }
    if ($pv.tailored -eq 1) { $f.Add(@(4, 'Tailored experiences is on: Microsoft uses your diagnostic data for tips and ads. Turn it off under Diagnostics & feedback.')) }
    elseif ($pv.tailored -eq 0) { $good += 'no tailored experiences' }
    $names = { param($a) $l = @($a | Select-Object -First 4 | ForEach-Object { Limit-Text $_ 16 }); ($l -join ', ') + $(if (@($a).Count -gt 4) { ' ...' } else { '' }) }
    if ($pv.location -eq 'Deny') { $good += 'location off' }
    elseif (@($pv.apps_location).Count) { $f.Add(@(4, "$(@($pv.apps_location).Count) apps may use your location: $(& $names $pv.apps_location). Settings > Privacy & security > Location.")) }
    foreach ($c in @(@('webcam', 'camera'), @('microphone', 'microphone'))) {
      $a = @($pv["apps_$($c[0])"])
      if ($a.Count) { $f.Add(@(4, "$($a.Count) app$(if ($a.Count -ne 1) { 's' }) may use the $($c[1]) if one is connected: $(& $names $a).")) }
    }
    if ($good.Count) { $f.Add(@(1, "Windows privacy: $($good -join ', ').")) }
  }
  , $f
}

function Test-SameDevice([string]$A, [string]$B) {
  # Two interfaces of one router usually differ only in the first byte's
  # "locally administered" bit and the last byte.
  # (Not $a / $b: names ignore case, so those would overwrite the [string] parameters.)
  $pa = $A.ToLower().Split(':-'); $pb = $B.ToLower().Split(':-')
  if ($pa.Count -ne 6 -or $pb.Count -ne 6) { return $A -eq $B }
  ($pa[1..4] -join ':') -eq ($pb[1..4] -join ':')
}

function Send-NetLines([switch]$Force) {
  $r = $NetInfo
  if (-not $r) { return }
  Send-HwLine ('@net ' + (ConvertTo-HwJson ([ordered]@{
          key = $r.keyHash; ssid = (Limit-Text $r.ssid 32); bssid = (Limit-Text $r.bssid 17); ch = (Limit-Text $r.ch 4)
          band = (Limit-Text $r.band 8); auth = (Limit-Text $r.auth 22); cipher = (Limit-Text $r.cipher 10)
          cat = (Limit-Text $r.cat 12); wired = [int](-not $r.wifi); ip = (Limit-Text $r.ip 15); prefix = [int]$r.prefix
          gw = (Limit-Text $r.gw 15); gwmac = (Limit-Text $r.gwmac 17); dns = (Limit-Text $r.dnsText 40)
          arpdup = (Limit-Text (@($r.arpdup) -join ', ') 40); trusted = [int]$r.trusted
          gwchg = [int]$r.gwChanged; dnschg = [int]$r.dnsChanged
          pend = [int]$r.pending + [int]$r.v6Changed; pseq = [int]$S.pendSeq
          pcw = $(if ($PcWatch) { [int]$PcWatch.pending.Count } else { 0 }); wseq = [int]$S.pcwSeq })))
  # PC security's extra findings: when they change, on connect, and every 5 minutes.
  $pcx = Get-PcxFindings $r
  $h = Get-ShortHash ((@($pcx | ForEach-Object { "$($_[0])$($_[1])" }) -join "`n") + $r.keyHash)
  if ($h -ne $Watch.pcxHash -or $Force -or (Get-Ms) - $Watch.pcxAt -gt 300000) {
    $Watch.pcxHash = $h; $Watch.pcxAt = Get-Ms
    Send-Findings 'pcx' $pcx 0 -Quiet
  }
  $S.listenPorts = @($r.ports | Where-Object { $_ })   # for Connections ("Incoming")
  if (-not $r.full) { return }
  $av = @($r.av | Where-Object { $_.on }) + @($r.av | Where-Object { -not $_.on }) | Select-Object -First 1
  $ports = @($r.ports | Select-Object -First 8 | ForEach-Object { , @([int]$_[0], (Limit-Text $_[1] 12)) })
  Send-HwLine ('@pcsec ' + (ConvertTo-HwJson ([ordered]@{
          fw = @($r.fw); av = (Limit-Text $av.name 28); avon = $(if ($av) { [int]$av.on } else { -1 })
          avok = $(if ($av) { [int]$av.ok } else { -1 }); defrt = $(if ($null -ne $r.defRt) { [int]$r.defRt } else { -1 })
          defsig = $(if ($null -ne $r.defSig) { [int]$r.defSig } else { -1 }); upd = $(if ($null -ne $r.updDays) { [int]$r.updDays } else { -1 })
          uac = $(if ($null -ne $r.uac) { [int]$r.uac } else { -1 }); nports = @($r.ports).Count; ports = $ports })))
}

function Update-NetChecks([long]$now) {
  $res = Receive-Bg 'net' 90000
  if ($null -ne $res) {
    $r = $res | Where-Object { $_ -is [hashtable] } | Select-Object -First 1
    if ($r) { Update-NetInfo $r }
  }
  if (-not $Bg.net -and $now -ge $Due.net) {
    $full = $now -ge $Due.netFull
    if ($full) { $Due.netFull = $now + 300000 }
    $Due.net = $now + 30000
    $null = Start-Bg 'net' $NetCheckScript @($full, $PeersPath, $PeerRuleName)
  }
  $lan = Receive-Bg 'lan' 60000
  if ($null -ne $lan) { Complete-LanScan @($lan | Where-Object { $_ -is [hashtable] }) }
  $up = Receive-Bg 'upnp' 60000
  if ($null -ne $up) { Complete-Upnp ($up | Where-Object { $_ -is [hashtable] } | Select-Object -First 1) }
  $po = Receive-Bg 'ports' 110000
  if ($null -ne $po) { Complete-Ports @($po | Where-Object { $_ -is [hashtable] }) }
  $tl = Receive-Bg 'tls' 60000
  if ($null -ne $tl) { Complete-Tls @($tl | Where-Object { $_ -is [hashtable] }) }
  $dn = Receive-Bg 'dns' 60000
  if ($null -ne $dn) { Complete-Dns ($dn | Where-Object { $_ -is [hashtable] } | Select-Object -First 1) }
  $ex = Receive-Bg 'expose' 60000
  if ($null -ne $ex) { Complete-Expose ($ex | Where-Object { $_ -is [hashtable] } | Select-Object -First 1) }
  $vp = Receive-Bg 'vpn' 60000
  if ($null -ne $vp) { Complete-Vpn ($vp | Where-Object { $_ -is [hashtable] } | Select-Object -First 1) }
  $gu = Receive-Bg 'guest' 60000
  if ($null -ne $gu) { Complete-Guest ($gu | Where-Object { $_ -is [hashtable] } | Select-Object -First 1) }
}

function Get-CertName([string]$Dn) {
  # "CN=GTS Root R1, O=Google Trust Services LLC, C=US" -> "Google Trust Services LLC"
  if ($Dn -match '(?:^|,\s*)O="?([^",]+)') { return $Matches[1] }
  if ($Dn -match '(?:^|,\s*)CN="?([^",]+)') { return $Matches[1] }
  $Dn
}

# Products that decrypt HTTPS on purpose (company proxies, antivirus web shields, debugging proxies).
$Interceptors = 'Zscaler', 'Netskope', 'Fortinet', 'FortiGate', 'Palo Alto', 'Blue Coat', 'Sophos', 'Avast', 'AVG', 'Kaspersky',
'ESET', 'Bitdefender', 'Cisco Umbrella', 'Forcepoint', 'McAfee', 'Trend Micro', 'Untangle', 'Barracuda', 'WatchGuard', 'Check Point',
'mitmproxy', 'Charles', 'Fiddler', 'PortSwigger', 'Burp', 'Lightspeed', 'Securly', 'GoGuardian', 'Menlo', 'iboss'

function Complete-Tls($res) {
  $took = (Get-Ms) - $S.tlsStarted
  $f = New-Object Collections.Generic.List[object]
  $ok = @($res | Where-Object { -not $_.error })
  $bad = @($ok | Where-Object { $_.errors -and $_.errors -ne 'None' })
  foreach ($r in $bad) { $f.Add(@(3, "$($r.host): the certificate fails Windows' check ($($r.errors)). Something between you and the site is intercepting HTTPS, or this PC's clock is wrong.")) }
  $vendors = @()
  foreach ($r in $ok) { foreach ($v in $Interceptors) { if ("$($r.root) $($r.issuer)" -match [regex]::Escape($v)) { $vendors += $v } } }
  $vendors = @($vendors | Select-Object -Unique)
  if ($vendors) { $f.Add(@(2, "HTTPS is being decrypted by $($vendors -join ', ') (its certificate is installed on this PC): your company or security software can read your HTTPS traffic here.")) }
  $issuers = @($ok | ForEach-Object { Get-CertName $_.issuer } | Select-Object -Unique)
  if ($ok.Count -ge 4 -and $issuers.Count -eq 1 -and -not $vendors) {
    $f.Add(@(3, "All $($ok.Count) sites came with certificates from the same issuer ($($issuers[0])). Real sites use different ones: something is intercepting HTTPS."))
  }
  if (-not $bad.Count -and -not $vendors -and -not ($ok.Count -ge 4 -and $issuers.Count -eq 1)) {
    if ($ok.Count) { $f.Add(@(1, "HTTPS isn't intercepted: $($ok.Count) sites checked, each with a trusted certificate from its own usual authority.")) }
  }
  foreach ($r in $ok) { $f.Add(@(4, "$($r.host): signed by $(Get-CertName $r.issuer)$(if ($r.root -and (Get-CertName $r.root) -ne (Get-CertName $r.issuer)) { ', root ' + (Get-CertName $r.root) })")) }
  foreach ($r in @($res | Where-Object { $_.error })) { $f.Add(@(4, "$($r.host): couldn't connect ($(Limit-Text $r.error 60)): blocked or offline?")) }
  if (-not $ok.Count) { $f.Insert(0, @(2, 'Could not reach any of the test sites: no internet, or everything is blocked.')) }
  Send-Findings 'tls' $f $took
}

function Complete-Dns($r) {
  $took = (Get-Ms) - $S.dnsStarted
  $f = New-Object Collections.Generic.List[object]
  if (-not $r) { $f.Add(@(2, 'The DNS check did not finish.')); Send-Findings 'dns' $f $took; return }
  $proven = 0; $none = 0
  # (Not "$s": PowerShell names ignore case, and a local $s hides the
  # companion's $S from Send-HwLine, which then thinks the board is gone.)
  foreach ($site in @($r.sites)) {
    if (-not @($site.ips).Count) { $none++; $f.Add(@(2, "$($site.host): your DNS gave no address.")); continue }
    if ($site.error) { $f.Add(@(4, "$($site.host) -> $($site.ips[0]): couldn't connect to check it ($(Limit-Text $site.error 50)).")); continue }
    if ($site.errors -and $site.errors -ne 'None') {
      $f.Add(@(3, "$($site.host): your DNS sent it to $($site.ips[0]), which can't prove it's $($site.host) ($($site.errors)). Your DNS may be hijacked."))
    } else { $proven++ }
  }
  $n = @($r.sites).Count
  if ($proven -eq $n) { $f.Insert(0, @(1, "DNS answers are genuine: all $n test sites proved who they are at the addresses your DNS gave.")) }
  elseif ($proven) { $f.Add(@(1, "$proven of $n sites proved who they are at the addresses your DNS gave.")) }
  if (@($r.nxIps).Count) {
    $f.Add(@(2, "Your DNS answers even for a name that doesn't exist ($($r.nxIps[0])). Your provider or router redirects typos, usually to ad pages; it can also hide real problems."))
  } else { $f.Add(@(1, "Names that don't exist get a proper 'no such name'.")) }
  if (-not @($r.rbCtl).Count) { $f.Add(@(4, "Couldn't test DNS rebinding protection: the test service (nip.io) didn't answer.")) }
  elseif (@($r.rbPriv | Where-Object { $_ }).Count) {
    $f.Add(@(2, "DNS rebinding protection is off: a public name pointing at a home address got through, so a website could reach your devices through your browser. Turn it on in the router's DNS settings."))
  } else { $f.Add(@(1, "DNS rebinding protection is on: public names can't point at addresses on your home network.")) }
  $hosts = @($r.hosts)
  if ($hosts.Count) {
    $f.Add(@(2, "This PC's hosts file overrides $($hosts.Count) name$(if ($hosts.Count -ne 1) { 's' }): $(($hosts | Select-Object -First 4) -join '; ')$(if ($hosts.Count -gt 4) { ' ...' }). Fine if you added them; malware does this too."))
  } else { $f.Add(@(1, "This PC's hosts file doesn't override any names.")) }
  if ($NetInfo -and $NetInfo.dnsText) { $f.Add(@(4, "DNS servers in use: $($NetInfo.dnsText).")) }
  Send-Findings 'dns' $f $took
}

function Complete-Expose($r) {
  $took = (Get-Ms) - $S.exposeStarted
  $f = New-Object Collections.Generic.List[object]
  if (-not $r -or $r.error) { $f.Add(@(2, $(if ($r.error) { "Couldn't check: $($r.error)." } else { 'The check did not finish.' }))); Send-Findings 'expose' $f $took; return }
  $where = "$($r.ip), the internet address of the network this PC is on"
  if ($r.none) { $f.Add(@(1, "Shodan has no record of anything open on $where. Good.")) }
  else {
    $ports = @($r.ports | Sort-Object { [int]$_ })
    $risky = @{ 21 = 'FTP'; 22 = 'SSH'; 23 = 'Telnet'; 445 = 'file sharing'; 554 = 'camera stream'; 1883 = 'MQTT'; 3389 = 'Remote Desktop'; 5555 = 'Android debugging'; 5900 = 'VNC'; 7547 = 'TR-069'; 8554 = 'camera stream' }
    $named = @($ports | ForEach-Object { if ($risky.ContainsKey([int]$_)) { "$_ ($($risky[[int]$_]))" } else { "$_" } })
    $anyRisky = @($ports | Where-Object { $risky.ContainsKey([int]$_) }).Count -gt 0
    if ($ports.Count) { $f.Add(@($(if ($anyRisky) { 3 } else { 2 }), "Shodan has seen $($ports.Count) port$(if ($ports.Count -ne 1) { 's' }) open on ${where}: $($named -join ', '). Anyone on the internet can reach these.")) }
    else { $f.Add(@(1, "Shodan knows $where but has seen no open ports.")) }
    $vulns = @($r.vulns)
    if ($vulns.Count) { $f.Add(@(3, "Known vulnerabilities there ($($vulns.Count)): $(($vulns | Select-Object -First 6) -join ', ')$(if ($vulns.Count -gt 6) { ' ...' }). Update or replace whatever answers on those ports.")) }
    if (@($r.cpes).Count) { $f.Add(@(4, "Software seen: $((@($r.cpes) | Select-Object -First 4) -join ', ').")) }
    if (@($r.tags).Count) { $f.Add(@(4, "Tagged: $(@($r.tags) -join ', ').")) }
    if (@($r.hostnames).Count) { $f.Add(@(4, "Names: $((@($r.hostnames) | Select-Object -First 3) -join ', ').")) }
  }
  if ($r.ip6) {
    $ports6 = @($r.ports6 | Sort-Object { [int]$_ })
    if ($r.none6) { $f.Add(@(1, "Shodan has no record of this PC's IPv6 address $($r.ip6) (it changes every day or so, so that's expected).")) }
    elseif ($r.error6) { $f.Add(@(4, "Couldn't ask Shodan about this PC's IPv6 address $($r.ip6).")) }
    elseif ($ports6.Count) { $f.Add(@(3, "Shodan has seen port$(if ($ports6.Count -ne 1) { 's' }) $($ports6 -join ', ') open on this PC's IPv6 address $($r.ip6): reachable from the internet. Check the router's IPv6 firewall and this PC's.")) }
    else { $f.Add(@(1, "Shodan knows this PC's IPv6 address but has seen nothing open.")) }
    $v6v = @($r.vulns6 | Where-Object { $_ })   # (@($null) counts 1)
    if ($v6v.Count) { $f.Add(@(3, "Known vulnerabilities on the IPv6 address: $(($v6v | Select-Object -First 6) -join ', ').")) }
  }
  if ($r.has6) {
    $f.Add(@(4, 'With IPv6 every device here has its own public address, and Shodan only knows the ones it happened to scan. The router''s IPv6 firewall is what keeps them unreachable: make sure it''s on.'))
  }
  $f.Add(@(4, 'Shodan scans the internet every few days, so this can be days old. On a phone hotspot or public WiFi the address is shared with others, so results may not be about you.'))
  $f.Add(@(4, "This check sent your internet address$(if ($r.ip6) { 'es (IPv4 and IPv6)' }) to ipify.org (to learn $(if ($r.ip6) { 'them' } else { 'it' })) and to Shodan."))
  $f.Add(@(4, 'Active scans > Router openings asks your own router which ports it opened to the internet, and for which device.'))
  Send-Findings 'expose' $f $took
}

function Complete-Vpn($r) {
  $took = (Get-Ms) - $S.vpnStarted
  $f = New-Object Collections.Generic.List[object]
  if (-not $r) { $f.Add(@(2, 'The VPN check did not finish.')); Send-Findings 'vpn' $f $took; return }
  $e = if ($NetInfo -and $NetInfo.key) { $NetStore[$NetInfo.key] } else { $null }
  $tun = @($r.tunnels)
  $full = $tun | Where-Object { $_.idx -eq $r.v4if } | Select-Object -First 1
  $peerLines = @(Get-Content $PeersPath -ErrorAction Ignore | ForEach-Object { ($_ -replace '#.*$', '').Trim() } | Where-Object { $_ })
  if (-not $tun.Count) {
    $f.Add(@(4, 'No VPN tunnel is up right now. Connect WireGuard (or your VPN), then run this again to see what goes through it.'))
    if ($r.pub4) {
      if ($e) { $e.direct4 = $r.pub4; Save-NetStore }   # remembered, to compare with when a tunnel is up
      $f.Add(@(4, "Without a VPN, sites see this network's address $($r.pub4)$(if ($r.pub6) { " and this PC's IPv6 address $($r.pub6)" })."))
    }
  } else {
    foreach ($t in $tun) {
      $routes = @($t.routes | Where-Object { $_ -notmatch '^(0\.0\.0\.0/[01]|128\.0\.0\.0/1|::/[01]|8000::/1)$' })
      if ($t -eq $full) { $f.Add(@(1, "VPN '$($t.name)' is up ($($t.ip)) and carries all your internet traffic.")) }
      else {
        $f.Add(@(4, "VPN '$(Limit-Text $t.name 20)' ($($t.ip)) carries only $(if ($routes) { (($routes | Select-Object -First 3) -join ', ') + $(if ($routes.Count -gt 3) { ' ...' }) } else { 'its own addresses' }); the rest goes straight out via '$(Limit-Text $r.v4name 16)'. Right for reaching your PCs; it doesn't hide your browsing on public WiFi."))
      }
    }
    if ($full) {
      if ($r.pub4) {
        if ($e.direct4 -and $r.pub4 -eq $e.direct4) { $f.Add(@(3, "Sites still see this network's own address ($($r.pub4)): your traffic isn't leaving through the VPN (or the VPN ends on this same network).")) }
        else { $f.Add(@(1, "Sites see you as $($r.pub4)$(if ($e.direct4) { ", not this network's own $($e.direct4)" }).")) }
      }
      if ($r.v6if -and $r.v6if -ne $full.idx) {
        $f.Add(@(3, "IPv6 LEAKS around the VPN via '$(Limit-Text $r.v6name 16)'$(if ($r.pub6) { ": sites see $($r.pub6)" }). Add ::/0 to the tunnel's AllowedIPs, or turn IPv6 off on that adapter."))
      } elseif ($r.v6if) { $f.Add(@(1, 'IPv6 goes through the VPN too.')) }
      else { $f.Add(@(1, 'No IPv6 route outside the VPN: nothing leaks over IPv6.')) }
      if (@($full.dns).Count) {
        $f.Add(@(1, "DNS: lookups go to the VPN's DNS server$(if (@($full.dns).Count -ne 1) { 's' }) ($(@($full.dns) -join ', '))."))
      } else {
        $f.Add(@(2, "The VPN sets no DNS server, so lookups still go to $((@($r.dns) | Select-Object -First 2) -join ', ') outside it: that network sees which sites you visit. Add a DNS = line to the WireGuard config."))
      }
      if ($r.resolver -and $e.direct4 -and $r.resolver -eq $e.direct4) { $f.Add(@(2, "The DNS server that answered reaches the internet from this network's own address ($($r.resolver)): lookups leak around the VPN.")) }
    }
    if ($peerLines.Count) {
      $via = @($NetInfo.peerIps | Where-Object { $_ })
      if ($via.Count) { $f.Add(@(1, "Your other PCs in peers.txt reached through WireGuard: $($via -join ', ').")) }
      else { $f.Add(@(2, "peers.txt lists $($peerLines.Count) address$(if ($peerLines.Count -ne 1) { 'es' }), but none is reached through a WireGuard tunnel: check AllowedIPs, or that the tunnel is up.")) }
    } elseif (@($tun | Where-Object { $_.desc -match 'WireGuard|Wintun' -or $_.name -match 'WireGuard' }).Count) {
      $f.Add(@(4, "To see your other PCs' Claude sessions over WireGuard, put their tunnel addresses in %USERPROFILE%\.homewatch\peers.txt, one per line."))
    }
  }
  $heard = @($Peer.pcs.GetEnumerator() | Where-Object { (Get-Ms) - $_.Value -lt 120000 } | ForEach-Object { "$($_.Key) ($([int](((Get-Ms) - $_.Value) / 1000)) s ago)" })
  if ($heard.Count) { $f.Add(@(1, "Hearing from your other PCs: $($heard -join ', ').")) }
  if ($r.resolver) { $f.Add(@(4, "The DNS server answering for you reaches the internet from $($r.resolver).")) }
  $f.Add(@(4, "This check sent your internet address$(if ($r.pub6) { 'es' }) to ipify.org (to learn $(if ($r.pub6) { 'them' } else { 'it' })) and looked up a Google test name that tells which DNS server asked."))
  Send-Findings 'vpn' $f $took
}

function Complete-Guest($r) {
  $took = (Get-Ms) - $S.guestStarted
  $f = New-Object Collections.Generic.List[object]
  if (-not $r) { $f.Add(@(2, 'The guest network check did not finish.')); Send-Findings 'guest' $f $took; return }
  $targets = $S.guestTargets
  $nets = ($S.guestNets | ForEach-Object { '"' + $_ + '"' }) -join ', '
  $here = if ($NetInfo.ssid) { '"' + $NetInfo.ssid + '"' } else { 'this network' }
  $gwHit = @($r.hits | Where-Object { $_.ip -like 'gw:*' }) | Select-Object -First 1
  $hits = @($r.hits | Where-Object { $_.ip -notlike 'gw:*' })
  # Same addresses on both networks: the answers come from devices right here, so compare hardware addresses.
  $same = 0; $reach = 0
  foreach ($h in $hits) {
    $t = $targets[$h.ip]
    $how = @(); if ($h.ping) { $how += 'ping' }; if (@($h.open).Count) { $how += "port$(if (@($h.open).Count -ne 1) { 's' }) $(@($h.open) -join ', ')" }
    if ($h.mac -and $t.mac -and $h.mac -ne $t.mac) { continue }   # another device that happens to use that address here
    if ($h.mac -and $t.mac -and $h.mac -eq $t.mac) {
      $same++
      $f.Add(@(3, "$($t.label) on $($t.net) is right here on $here too (same hardware address, answers $($how -join ' and ')): the two networks aren't separated at all."))
    } else {
      $reach++
      $f.Add(@(3, "From $here, $($t.label) on $($t.net) answers ($($how -join ' and ')): guests can reach it. Turn on guest isolation in the router ('access local network: off')."))
    }
  }
  if (-not $same -and -not $reach) {
    $f.Insert(0, @(1, "From $here, nothing on $nets answered: $($r.tried) addresses tried (ping and 10 ports each). Guests are kept apart from your devices."))
  } else {
    $f.Insert(0, @(3, "$($same + $reach) of your devices on $nets can be reached from $here."))
  }
  if ($gwHit) {
    $f.Add(@(2, "The router's admin page answers on $here (port$(if (@($gwHit.open).Count -ne 1) { 's' }) $(@($gwHit.open) -join ', ')): guests can try to log in to it. Turn off admin access from the guest network if offered; use a strong admin password."))
  } else { $f.Add(@(1, "The router's admin page doesn't answer on $here.")) }
  $f.Add(@(4, "Run this with the PC on your guest WiFi (confirmed as yours). LAN devices there shows whether guests can see each other."))
  if ($f.Count -gt 24) { $more = $f.Count - 23; $f = @($f | Select-Object -First 23) + , @(4, "$more more not shown.") }
  Send-Findings 'guest' $f $took
}

function Send-ToolStatus([string]$Tool, [string]$State, [string]$Text) {
  if ($Tool -eq 'lanscan') { Send-LanStatus $State $Text; return }
  Send-HwLine ('@toolstatus ' + (ConvertTo-HwJson ([ordered]@{ tool = $Tool; state = $State; text = (Limit-Text $Text 60) })))
}

function Send-Findings([string]$Tool, $Findings, [long]$TookMs, [switch]$Quiet) {
  # Findings: @(mark, text) pairs; mark 1 ok, 2 warning, 3 problem, 4 note.
  $list = @($Findings | Select-Object -First 24)
  Send-HwLine ('@findstart ' + (ConvertTo-HwJson ([ordered]@{ tool = $Tool; key = $NetInfo.keyHash; n = $list.Count })))
  for ($i = 0; $i -lt $list.Count; $i++) {
    $txt = [string]$list[$i][1]
    if ($txt.Length -gt 200) { Write-HwLog "A $Tool finding was cut to 200 characters: '$($txt.Substring(0, 50))...'" -Key "cut-$Tool-$($txt.Substring(0, 30))" }
    Send-HwLine ('@find ' + (ConvertTo-HwJson ([ordered]@{ tool = $Tool; i = $i; m = [int]$list[$i][0]; t = (Limit-Text $txt 200) })))
  }
  Send-HwLine ('@finddone ' + (ConvertTo-HwJson ([ordered]@{ tool = $Tool; n = $list.Count; ms = $TookMs })))
  if (-not $Quiet) { Write-HwLog "$Tool check of $($NetInfo.key): $($list.Count) findings." -Always }
}

function Get-DeviceLabel([string]$Ip) {
  # "192.168.1.23 (Living Room TV)" from what the LAN scans found.
  $e = $NetStore[$NetInfo.key]
  if ($e -and $e.devices -is [hashtable]) {
    foreach ($d in $e.devices.Values) { if ($d.ip -eq $Ip -and ($d.name -or $d.kind)) { return "$Ip ($(@($d.name, $d.kind) | Where-Object { $_ } | Select-Object -First 1))" } }
  }
  if ($Ip -eq $NetInfo.gw) { return "$Ip (router)" }
  $Ip
}

function Complete-Upnp($r) {
  $took = (Get-Ms) - $S.upnpStarted
  $f = New-Object Collections.Generic.List[object]
  # The router's firmware: flaws in it are one of the main ways into a home network.
  $maker = if ($NetInfo -and $NetInfo.gwmac) { Get-Maker $NetInfo.gwmac } else { '' }
  if (-not $r -or -not $r.found) {
    $f.Add(@(1, 'No router answered UPnP: it is off (good) or hidden, so devices can''t open ports to the internet by themselves.'))
    $f.Add(@(4, "The router doesn't describe itself here$(if ($maker -and $maker -ne 'private address') { " (its network chip: $maker)" }), so its firmware can't be read. Check its update page now and then: router flaws are a common way in."))
    Send-Findings 'upnp' $f $took; return
  }
  $who = @($r.name, $r.model) | Where-Object { $_ } | Select-Object -First 1
  $fw = (@($r.model, $r.modelNum) | Where-Object { $_ }) -join ' '
  if ($fw) { $f.Add(@(4, "Router: $(Limit-Text $fw 60). Keep its firmware up to date (its update page): router flaws are a common way in.")) }
  $f.Add(@(2, "UPnP is ON at $($r.from) ($who): any device or app on your network can open ports to the internet without asking. Turn it off in the router unless a game console needs it."))
  if ($r.error) { $f.Add(@(4, "Couldn't read its port list ($($r.error)).")) }
  elseif (-not @($r.maps).Count) { $f.Add(@(1, 'No ports are open through UPnP right now.')) }
  $risky = @{ 21 = 'FTP'; 22 = 'SSH'; 23 = 'Telnet'; 80 = 'web page'; 445 = 'file sharing'; 554 = 'camera stream'; 3389 = 'Remote Desktop'; 5555 = 'Android debugging'; 5900 = 'VNC remote screen'; 8080 = 'web page'; 8554 = 'camera stream' }
  foreach ($m in @($r.maps)) {
    $isRisky = $risky.ContainsKey([int]$m.port)
    $what = if ($isRisky) { ' = ' + $risky[[int]$m.port] } else { '' }
    $desc = if ($m.desc) { ' "' + $m.desc + '"' } else { '' }
    $off = if (-not $m.on) { ' (disabled)' } else { '' }
    $only = if ($m.remote) { ' (only from ' + $m.remote + ')' } else { '' }
    $target = (Get-DeviceLabel $m.client) + ':' + $m.port
    $f.Add(@($(if ($isRisky) { 3 } else { 2 }), "Port $($m.ext)/$($m.proto) open to the internet -> $target$what$desc$off$only"))
  }
  if ($r.ext) {
    $p = $r.ext.Split('.') | ForEach-Object { [int]$_ }
    $private = $p[0] -eq 10 -or ($p[0] -eq 172 -and $p[1] -ge 16 -and $p[1] -le 31) -or ($p[0] -eq 192 -and $p[1] -eq 168) -or ($p[0] -eq 100 -and $p[1] -ge 64 -and $p[1] -le 127)
    if ($private) { $f.Add(@(4, "The router's internet address is $($r.ext), a private one: there's another router or your provider's network in front of it, so these ports may not reach the internet.")) }
    else { $f.Add(@(4, "The router's internet address: $($r.ext).")) }
  }
  $f.Add(@(4, 'Security > Internet exposure shows this from the outside: what Shodan has seen open on your internet address.'))
  Send-Findings 'upnp' $f $took
}

function Get-ServiceNotes([int]$Port, $I) {
  # What one open service said about itself, as @(mark, what, advice) items:
  # mark 4 = a note (joined into the device's line), 2/3 = a finding of its own.
  $out = New-Object Collections.Generic.List[object]
  $b = [string]$I.banner
  switch ($Port) {
    22 {
      if (-not $b) { break }
      $sw = $b -replace '^SSH-[\d.]+-', ''
      if ($b -match '^SSH-1\.') { $out.Add(@(3, "SSH that still allows version 1 ($(Limit-Text $sw 24))", 'SSH version 1 is broken: update the device or turn SSH off')) }
      elseif ($sw -match '(?i)dropbear_(\d{4})\.(\d+)' -and [int]$Matches[1] -lt 2020) { $out.Add(@(2, "old SSH server (Dropbear $($Matches[1]).$($Matches[2]))", 'from before 2020: the device probably gets no updates; look for a firmware update')) }
      elseif ($sw -match '(?i)OpenSSH_(\d+)\.(\d+)' -and [int]$Matches[1] -lt 7) { $out.Add(@(2, "very old SSH server (OpenSSH $($Matches[1]).$($Matches[2]))", 'look for an update')) }
      else { $out.Add(@(4, "SSH $(Limit-Text $sw 24)", '')) }
    }
    21 {
      if (-not $b) { break }
      if ($b -match '(?i)vsFTPd 2\.3\.4') { $out.Add(@(3, 'FTP server vsFTPd 2.3.4', 'that version shipped with a backdoor: turn FTP off and update the device')) }
      else { $out.Add(@(4, "FTP says ""$(Limit-Text ($b -replace '^\d+[ -]', '') 30)""", '')) }
    }
    { $_ -in 80, 8080, 7547 } {
      $sv = [string]$I.server
      if ($sv -match '(?i)^Boa/') { $out.Add(@(2, "web server $(Limit-Text $sv 20) on $Port", 'unmaintained since 2005, with known holes: update the firmware or replace the device')) }
      elseif ($sv -match '(?i)uc-httpd') { $out.Add(@(3, "web server uc-httpd on $Port (Xiongmai cameras and recorders)", 'these have known backdoors: keep it off the internet, update or replace it')) }
      elseif ($sv -match '(?i)RomPager/(\d+)\.(\d+)' -and ([int]$Matches[1] -lt 4 -or ([int]$Matches[1] -eq 4 -and [int]$Matches[2] -lt 34))) { $out.Add(@(3, "web server RomPager $($Matches[1]).$($Matches[2]) on $Port", 'it has the "Misfortune Cookie" hole: update the router''s firmware or replace it')) }
      elseif ($sv -match '(?i)GoAhead-Webs') { $out.Add(@(2, "web server GoAhead-Webs on $Port", 'an old embedded web server with many known holes: look for a firmware update')) }
      elseif ($sv) { $out.Add(@(4, "web server $(Limit-Text $sv 24)", '')) }
      if ($I.basic) { $out.Add(@(2, "asks for a password over plain HTTP ($Port)", 'the password travels unencrypted on your network')) }
    }
    { $_ -in 443, 8443 } {
      if ($I.tls -in 'Tls', 'Tls11') { $out.Add(@(2, "HTTPS with outdated encryption on $Port ($($I.tls -replace 'Tls11', 'TLS 1.1' -replace '^Tls$', 'TLS 1.0'))", 'TLS 1.0 and 1.1 are retired: look for a firmware update')) }
      elseif ($I.tlsFail) { $out.Add(@(4, "no HTTPS handshake on $Port (old TLS only?)", '')) }
      if ($I.expired) { $out.Add(@(4, "certificate on $Port expired", '')) }
    }
    445 { if ($I.smb1) { $out.Add(@(3, 'file sharing that still accepts SMBv1', 'the old protocol WannaCry spread through: turn SMBv1 off on this device')) } }
    { $_ -in 554, 8554 } {
      if ($I.server) { $out.Add(@(4, "camera server $(Limit-Text $I.server 24)", '')) }
      if ($I.rtspOpen) { $out.Add(@(3, "camera stream on $Port plays WITHOUT a password ($(Limit-Text $I.rtspOpen 24))", 'anyone on your network can watch it: set a password in the camera''s settings')) }
      elseif ($I.rtspAuth) { $out.Add(@(4, "camera stream on $Port asks for a password", '')) }
    }
    5900 {
      $types = @($I.vncTypes)
      if ($types -contains 1) { $out.Add(@(3, 'VNC with NO password', 'anyone on your network can see and control this screen: set a password or turn VNC off')) }
      elseif ($types.Count) { $out.Add(@(4, 'VNC asks for a password', '')) }
    }
  }
  , $out
}

function Complete-Ports($res) {
  $took = (Get-Ms) - $S.portsStarted
  $f = New-Object Collections.Generic.List[object]
  # port = @(mark, what it is, advice); mark 3 problem, 2 warning, 4 just a note
  $about = @{
    21 = @(2, 'FTP (21)', 'passwords and files travel unencrypted'); 22 = @(4, 'SSH (22)', '')
    23 = @(3, 'Telnet (23)', 'logins travel unencrypted and it''s how most IoT malware gets in: turn it off or replace the device')
    80 = @(4, 'web page (80)', ''); 443 = @(4, 'web page (443)', '')
    445 = @(2, 'file sharing (445)', 'fine on a PC or NAS you share from; odd on anything else')
    554 = @(2, 'camera stream (554)', 'make sure the camera has a password set')
    1883 = @(2, 'MQTT (1883)', 'smart-home messages, often without a password')
    3389 = @(2, 'Remote Desktop (3389)', 'turn it off if you don''t use it')
    5555 = @(3, 'Android debugging (5555)', 'anyone on your network can take control of this device: turn it off')
    5900 = @(3, 'VNC remote screen (5900)', 'needs a strong password, or turn it off')
    7547 = @(2, 'TR-069 (7547)', 'your provider''s remote management of the router; normal on provider routers, but a past attack target')
    8080 = @(4, 'web page (8080)', ''); 8443 = @(4, 'web page (8443)', '')
    8554 = @(2, 'camera stream (8554)', 'make sure the camera has a password set'); 9100 = @(4, 'printer (9100)', '')
  }
  $clean = 0; $found = New-Object Collections.Generic.List[object]; $heard = 0
  foreach ($d in $res) {
    $open = @($d.open)
    if (-not $open.Count) { $clean++; continue }
    $who = Get-DeviceLabel $d.ip
    $info = if ($d.info -is [hashtable]) { $d.info } else { @{} }
    $heard += $info.Count
    $items = New-Object Collections.Generic.List[object]   # @(mark, what, advice)
    foreach ($p in $open) {
      $a = $about[[int]$p]
      if (-not $a) { $a = @(4, "port $p", '') }
      if ($d.ip -eq $NetInfo.gw -and ($p -eq 80 -or $p -eq 8080)) {
        if ([string]$info["$p"].location -match '^https://') { $a = @(4, "router admin page ($p, sends you on to HTTPS)", '') }
        else { $a = @(2, "router admin page over plain HTTP ($p)", 'its password travels unencrypted on your network: use HTTPS if the router offers it') }
      }
      if ($d.ip -eq $NetInfo.gw -and $p -eq 443) { $a = @(4, 'router admin page over HTTPS (443)', '') }
      $items.Add(@([int]$a[0], "$($a[1])$(if ($a[0] -ne 4) { ' open' })", [string]$a[2]))
    }
    foreach ($kv in $info.GetEnumerator()) {
      $sn = Get-ServiceNotes ([int]$kv.Key) $kv.Value   # a list: enumerate it, don't wrap it in @()
      foreach ($x in $sn) { $items.Add($x) }
    }
    $notes = @()
    foreach ($a in $items) {
      if ($a[0] -eq 4) { $notes += $a[1]; continue }
      $advice = [string]$a[2]   # each risky one is its own finding
      if ($advice) { $advice = $advice.Substring(0, 1).ToUpper() + $advice.Substring(1) + '.' }
      $found.Add(@([int]$a[0], "${who}: $($a[1]). $advice"))
    }
    if ($notes) { $found.Add(@(4, "${who}: $($notes -join ', ')")) }
  }
  $bad = @($found | Where-Object { $_[0] -eq 3 }).Count; $warn = @($found | Where-Object { $_[0] -eq 2 }).Count
  $f.Add(@($(if ($bad) { 3 } elseif ($warn) { 2 } else { 1 }), "Checked 16 telling ports on $(@($res).Count) devices and read what $heard of the open ones say about themselves: $bad problem$(if ($bad -ne 1) { 's' }), $warn warning$(if ($warn -ne 1) { 's' })."))
  foreach ($m in 3, 2, 4) { foreach ($x in $found) { if ($x[0] -eq $m) { $f.Add($x) } } }
  if ($clean) { $f.Add(@(1, "$clean device$(if ($clean -ne 1) { 's' }) with none of these ports open.")) }
  if ($f.Count -gt 24) { $more = $f.Count - 23; $f = @($f | Select-Object -First 23) + , @(4, "$more more not shown.") }
  Send-Findings 'ports' $f $took
}

function Start-PortsCheck {
  $ips = @($S.lanDevs | Where-Object { $_ -ne $NetInfo.ip })   # not this PC: PC security covers it
  $S.portsStarted = Get-Ms
  $null = Start-Bg 'ports' $PortsScript @(, [string[]]$ips)
  Send-ToolStatus 'ports' 'scanning' "Checking ports on $($ips.Count) devices"
}

function Send-LanStatus([string]$State, [string]$Text) {
  Send-HwLine ('@lanstatus ' + (ConvertTo-HwJson ([ordered]@{ state = $State; text = (Limit-Text $Text 60) })))
}

function Invoke-BoardRequest([string]$Line) {
  # What the board can ask for, always about the network this PC is on:
  #   @req lanscan {"key":..., "confirm":0|1}   find its devices        (ACTIVE)
  #   @req upnp    {"key":..., "confirm":0|1}   router's open ports     (ACTIVE)
  #   @req ports   {"key":..., "confirm":0|1}   risky ports on devices  (ACTIVE)
  #   @req netok   {"key":...}                  its new router address / DNS servers are fine
  #   @req guest   {"key":..., "confirm":0|1}   from here, can your other networks' devices be reached? (ACTIVE)
  #   @req karma   {"key":..., "confirm":0|1}   may the BOARD run its fake-hotspot test? (ACTIVE: it
  #                                             transmits WiFi probe requests; the companion only checks the gate)
  #   @req tls / dns / expose / vpn {"key":...} HTTPS, DNS, internet-exposure and VPN checks: they only
  #                                             talk to public sites, so they're fine on any network
  # confirm = "this is my network". The key must match the network the PC is
  # on right now, so a request meant for one network can never act on another,
  # and the active ones only run on a network confirmed as yours.
  # Two more are about this PC, not a network (no key):
  #   @req pcok  {}               what the PC watch found new is yours: accept it
  #   @req focus {"sid":...}      bring that Claude session's window to the front
  $parts = $Line -split ' ', 3
  $tool = $parts[1]
  if ($tool -notin 'lanscan', 'upnp', 'ports', 'netok', 'tls', 'dns', 'expose', 'vpn', 'guest', 'karma', 'pcok', 'focus',
    'hotspot', 'restore', 'bakskip') { return }
  $j = $null
  try { $j = ConvertFrom-Json $parts[2] } catch {}
  if ($tool -eq 'pcok') { Approve-PcWatch; return }
  if ($tool -eq 'focus') { Invoke-Focus (Limit-Text $j.sid 6); return }
  if ($tool -eq 'hotspot') { if ($j) { Set-Hotspot $j }; return }   # count this network as a hotspot, or not
  if ($tool -eq 'restore') { Send-Restore; return }                  # put the offered backup on this board
  if ($tool -eq 'bakskip') {                                         # start fresh: don't offer it again
    if ($null -eq $Backup) { Read-Backup }
    if ($BakState.board) { $Backup.skipped[$BakState.board] = Get-UnixMs; Save-Backup }
    $BakState.offering = ''
    Write-HwLog "Board $($BakState.board): restore declined; it starts fresh." -Always
    return
  }
  $n = $NetInfo
  if (-not $j -or -not $n -or -not $n.key -or [string]$j.key -ne $n.keyHash) {
    Send-ToolStatus $(if ($tool -eq 'netok') { 'lanscan' } else { $tool }) 'error' 'The network changed: look again'
    return
  }
  $e = $NetStore[$n.key]
  if ($tool -eq 'netok') {
    # Accept what's new on this network: router address, DNS servers, IPv6 router, new devices.
    $e.gwmac = $n.gwmac; $e.dns = $n.dnsText
    if ($n.v6mac) { $e.v6mac = $n.v6mac }
    $e.logged = @{}   # a later change gets logged again
    $took = 0
    if ($e.pending -is [hashtable] -and $e.pending.Count) {
      if (-not ($e.devices -is [hashtable])) { $e.devices = @{} }
      foreach ($kv in @($e.pending.GetEnumerator())) {
        $p = $kv.Value
        $e.devices[$kv.Key] = @{ first = $p.first; last = (Get-UnixMs); ip = $p.ip; name = $p.name; kind = $p.kind; how = 'accepted' }
        $took++
      }
      $e.pending = @{}
    }
    Save-NetStore
    Write-HwLog "Accepted the router, DNS servers, IPv6 router and $took new device$(if ($took -ne 1) { 's' }) of $($n.key) as normal." -Always
    Update-NetInfo $n
    return
  }
  if ($tool -in 'tls', 'dns', 'expose', 'vpn') {   # no confirmation needed: nothing on the network is probed
    if ($Bg[$tool]) { Send-ToolStatus $tool 'scanning' 'Already running'; return }
    $S["${tool}Started"] = Get-Ms
    $check = @{ tls = $TlsScript; dns = $DnsScript; expose = $ExposeScript; vpn = $VpnScript }[$tool]
    $null = Start-Bg $tool $check @()
    Send-ToolStatus $tool 'scanning' $(switch ($tool) { 'tls' { 'Opening 5 HTTPS sites' } 'dns' { 'Looking up 5 sites' } 'vpn' { 'Reading routes, asking ipify.org' } default { 'Asking Shodan' } })
    Write-HwLog "$tool check started." -Always
    return
  }
  $slot = @{ lanscan = 'lan'; upnp = 'upnp'; ports = 'ports'; guest = 'guest'; karma = 'karma' }[$tool]
  if ($Bg[$slot] -or ($tool -eq 'ports' -and $S.thenPorts)) { Send-ToolStatus $tool 'scanning' 'Already running'; return }
  if (-not $n.gwmac) { Send-ToolStatus $tool 'error' "Can't see the router's hardware address"; return }
  if ($e.trustedMac -ne $n.gwmac) {
    if ([int]$j.confirm -ne 1) { Send-ToolStatus $tool 'untrusted' 'Confirm this is your network first'; return }
    $e.trustedMac = $n.gwmac; Save-NetStore; $n.trusted = $true
    Write-HwLog "Marked $($n.key) (router $($n.gwmac)) as your network: active scans allowed." -Always
    Send-NetLines
  }
  switch ($tool) {
    'lanscan' { Start-LanScan; Write-HwLog "LAN scan of $($n.key) started." -Always }
    'upnp' {
      $S.upnpStarted = Get-Ms
      $null = Start-Bg 'upnp' $UpnpScript @([string]$n.gw)
      Send-ToolStatus 'upnp' 'scanning' 'Asking the router'
      Write-HwLog "UPnP check of $($n.key) started." -Always
    }
    'ports' {
      # The devices from a LAN scan of this network in the last 30 minutes, or a new scan first.
      if ($S.lanDevs -and $S.lanDevsKey -eq $n.key -and (Get-Ms) - $S.lanDevsAt -lt 1800000) { Start-PortsCheck }
      elseif ($Bg.lan) { $S.thenPorts = $true; Send-ToolStatus 'ports' 'scanning' 'Finding devices first' }
      else { $S.thenPorts = $true; Start-LanScan; Send-ToolStatus 'ports' 'scanning' 'Finding devices first' }
      Write-HwLog "Port check of $($n.key) started." -Always
    }
    'guest' { Start-GuestCheck }
    'karma' {
      # The board does the radio part itself; this only says the gate is open.
      Send-ToolStatus 'karma' 'go' 'Your network: go ahead'
      Write-HwLog "Fake-hotspot test on $($n.key) allowed (the board transmits probe requests for made-up names)." -Always
    }
  }
}

function Start-GuestCheck {
  # Targets: the routers and devices of your OTHER confirmed networks, as their
  # LAN scans found them. From the network the PC is on now (your guest WiFi),
  # none of them should answer.
  $n = $NetInfo
  $targets = @{}   # ip -> @{ net = its network's name; label }
  $nets = @()
  foreach ($kv in @($NetStore.GetEnumerator())) {
    $o = $kv.Value
    if ($kv.Key -eq $n.key -or -not $o.trustedMac -or -not ($o.devices -is [hashtable]) -or -not $o.devices.Count) { continue }
    $parts = $kv.Key.Split('|'); $netName = $parts[0]; $nets += $netName
    if ($parts.Count -ge 2 -and $parts[1] -match '^\d+\.\d+\.\d+\.\d+$') { $targets[$parts[1]] = @{ net = $netName; label = "$($parts[1]) (its router)"; mac = $o.gwmac } }
    foreach ($d in $o.devices.Values) {
      if (-not $d.ip -or $d.ip -notmatch '^\d+\.\d+\.\d+\.\d+$' -or $targets[$d.ip]) { continue }
      $what = @($d.name, $d.kind) | Where-Object { $_ } | Select-Object -First 1
      $mac = @($o.devices.GetEnumerator() | Where-Object { $_.Value -eq $d -and $_.Key -notlike 'ip:*' } | ForEach-Object { $_.Key }) | Select-Object -First 1
      $targets[$d.ip] = @{ net = $netName; label = "$($d.ip)$(if ($what) { " ($what)" })"; mac = $mac }
    }
  }
  if (-not $targets.Count) { Send-ToolStatus 'guest' 'error' 'Run LAN devices on your main network first'; return }
  $ips = @($targets.Keys | Where-Object { $_ -ne $n.ip } | Select-Object -First 64)
  $S.guestStarted = Get-Ms; $S.guestTargets = $targets; $S.guestNets = @($nets | Select-Object -Unique)
  $null = Start-Bg 'guest' $GuestScript @([string[]]$ips, [string]$n.gw, [int]$n.ifIndex)
  Send-ToolStatus 'guest' 'scanning' "Trying $($ips.Count) addresses on your other network"
  Write-HwLog "Guest network check from $($n.key) started: $($ips.Count) targets on $($S.guestNets -join ', ')." -Always
}

function Start-LanScan {
  $n = $NetInfo
  $S.lanStarted = Get-Ms
  $null = Start-Bg 'lan' $LanScanScript @([int]$n.ifIndex, [string]$n.ip, [int]$n.prefix, [string]$n.mymac)
  Send-LanStatus 'scanning' "Scanning $(if ($n.prefix -lt 24) { 'the /24 around this PC' } else { "$($n.ip)/$($n.prefix)" })"
}

# Who made a device, from the first half of its hardware address (the IEEE's
# public registry, oui.txt beside the companion).
$Oui = $null
function Get-Maker([string]$Mac) {
  $h = $Mac.Replace(':', '').Replace('-', '').ToUpper()
  if ($h.Length -lt 6) { return '' }
  if ('2367ABEF'.Contains([string]$h[1])) { return 'private address' }   # made up: a phone or PC hiding its real one
  if ($null -eq $script:Oui) {
    $script:Oui = @{}
    $paths = @(Join-Path $DataDir 'oui.txt')
    if ($PSScriptRoot) { $paths += Join-Path $PSScriptRoot 'oui.txt' }
    foreach ($p in $paths) {
      if (-not [IO.File]::Exists($p)) { continue }
      foreach ($l in [IO.File]::ReadAllLines($p, $Utf8)) { if ($l.Length -gt 7) { $script:Oui[$l.Substring(0, 6)] = $l.Substring(7) } }
      break
    }
  }
  [string]$Oui[$h.Substring(0, 6)]
}

function Test-Gadget($d) {
  if ($d.tag) { return $false }   # the router, this PC
  "$($d.name) $($d.kind)" -match '(?i)chromecast|airplay|\bTV\b|roku|sonos|echo|alexa|nest|\bhue\b|smart|plug|bulb|camera|\bcam\b|doorbell|printer|speaker|vacuum|thermostat|\bring\b|tuya|espressif|shelly|\bwiz\b|lifx|ecobee|tado|ezviz|hikvision|dahua|wyze|reolink|arlo|kasa|meross|yeelight|broadlink|switchbot|roomba|ikea'
}

# LAN devices' extra findings ("lanx"): smart gadgets sharing the network
# with your PCs, and who hands out addresses (a second router).
function Send-LanExtras($devs, $dh) {
  $n = $NetInfo
  $f = New-Object Collections.Generic.List[object]
  $g = @($devs | Where-Object { Test-Gadget $_ })
  if ($g.Count) {
    $f.Add(@(2, "$($g.Count) smart gadget$(if ($g.Count -ne 1) { 's share' } else { ' shares' }) this network with your PCs. A hacked one could reach them: put gadgets on a guest or IoT network if the router has one."))
    # Which ones, as many as fit in one finding (the board shows 200 characters).
    $list = 'Gadgets: '
    for ($i = 0; $i -lt $g.Count; $i++) {
      $item = "$(Limit-Text (@($g[$i].name, $g[$i].kind) | Where-Object { $_ } | Select-Object -First 1) 20) ($($g[$i].ip))"
      $more = $g.Count - $i - 1
      $tail = if ($more) { ", +$more more." } else { '.' }
      if (($list + $item + $tail).Length -gt 200 -and $i) { $list = $list.TrimEnd(', ') + ", +$($g.Count - $i) more."; break }
      $list += $item + $(if ($more) { ', ' } else { '.' })
    }
    $f.Add(@(4, $list))
  } else { $f.Add(@(1, 'No smart gadgets found sharing this network with your PCs.')) }
  if ($dh) {
    $srv = @($dh.servers | Where-Object { $_ })
    if ($dh.error) { $f.Add(@(4, "Couldn't ask who hands out addresses ($(Limit-Text $dh.error 60)).")) }
    elseif ($srv.Count -gt 1) { $f.Add(@(3, "$($srv.Count) devices hand out addresses here: $($srv -join ', '). Only one should; a second one can redirect everyone's traffic. Find it in the list and turn its DHCP off.")) }
    elseif ($srv.Count -eq 1 -and $srv[0] -eq $n.gw) { $f.Add(@(1, "Only the router ($($srv[0])) hands out addresses: no second router.")) }
    elseif ($srv.Count -eq 1) { $f.Add(@(2, "Addresses are handed out by $($srv[0]), not the router ($($n.gw)). Fine if that's a mesh base or your own server; otherwise it may be a rogue router.")) }
    else { $f.Add(@(4, 'No device answered the "who hands out addresses" question; Windows may have taken the answer itself.')) }
  }
  Send-Findings 'lanx' $f 0 -Quiet
}

function Complete-LanScan($devs) {
  $n = $NetInfo
  if (-not $n -or -not $n.key) { return }
  $e = $NetStore[$n.key]
  if (-not ($e.devices -is [hashtable])) { $e.devices = @{} }
  $dh = @($devs | Where-Object { $_.__dhcp }) | Select-Object -First 1
  $devs = @($devs | Where-Object { -not $_.__dhcp })
  foreach ($d in $devs) { if (-not $d.kind -and $d.mac) { $d.kind = Get-Maker $d.mac } }   # who made it, when it doesn't say
  $now = Get-UnixMs
  $newCount = 0
  foreach ($d in $devs) {
    $id = if ($d.mac) { $d.mac } else { "ip:$($d.ip)" }
    $d.isNew = -not $e.devices.ContainsKey($id)
    if ($d.isNew) { $newCount++; $e.devices[$id] = @{ first = $now } }
    $k = $e.devices[$id]; $k.ip = $d.ip; $k.last = $now; if ($d.name) { $k.name = $d.name }; if ($d.kind) { $k.kind = $d.kind }
    $d.tag = if ($d.ip -eq $n.ip) { 'this PC' } elseif ($d.ip -eq $n.gw) { 'router' } else { '' }
  }
  Save-NetStore
  $S.lanDevs = @($devs | ForEach-Object { $_.ip }); $S.lanDevsKey = $n.key; $S.lanDevsAt = Get-Ms
  if ($S.thenPorts) { $S.thenPorts = $false; Start-PortsCheck }   # "Open ports" asked for a scan first
  $took = (Get-Ms) - $S.lanStarted
  Send-HwLine ('@lanstart ' + (ConvertTo-HwJson ([ordered]@{ key = $n.keyHash; n = $devs.Count })))
  $i = 0
  foreach ($d in $devs) {
    Send-HwLine ('@lan ' + (ConvertTo-HwJson ([ordered]@{ i = $i; ip = $d.ip; mac = (Limit-Text $d.mac 17); name = (Limit-Text $d.name 32)
            kind = (Limit-Text $d.kind 20); new = [int]$d.isNew; live = [int]$d.live; tag = $d.tag })))
    $i++
  }
  Send-HwLine ('@landone ' + (ConvertTo-HwJson ([ordered]@{ key = $n.keyHash; n = $devs.Count; new = $newCount; ms = [long]$took })))
  Send-LanExtras $devs $dh
  Write-HwLog "LAN scan of $($n.key): $($devs.Count) devices, $newCount new, $([int]($took / 1000)) s; DHCP servers: $(@($dh.servers) -join ', ')$(if ($dh.error) { " ($($dh.error))" })." -Always
}

# ------------------------------------------------------------------ Claude sessions from your other PCs
# Companions share their recent Claude sessions so the board shows every PC's:
# small UDP packets on port 47811, one per session, with its title and last
# few steps (the same tool names and short labels the board already gets).
# Sent and accepted only on a home network (Windows calls it Private, or you
# confirmed it as yours on the board), plus to/from the WireGuard peers in
# peers.txt. Never on work or public WiFi. Receiving needs a firewall rule
# (companion\allow-peers.ps1, once per PC).
$PeerSessions = @{}   # session id -> @{ pc; title; events; heard }
$PeerSeen = New-Object 'Collections.Generic.HashSet[string]'   # steps already passed to the board
$Peer = @{ rx = $null; rxFailed = $false; tx = $null; pcs = @{} }
$Due.peers = 0L

function Get-IPv4Number([string]$Ip) {
  $b = [Net.IPAddress]::Parse($Ip).GetAddressBytes(); [Array]::Reverse($b)
  [uint64][BitConverter]::ToUInt32($b, 0)
}

function Get-Broadcast([string]$Ip, [int]$Prefix) {
  $size = [uint64][Math]::Pow(2, 32 - $Prefix)
  $n = Get-IPv4Number $Ip
  $bytes = [BitConverter]::GetBytes([uint32](($n - ($n % $size)) + $size - 1)); [Array]::Reverse($bytes)
  ([Net.IPAddress]$bytes).ToString()
}

function Test-PeerSource([string]$Src) {
  $n = $NetInfo
  if (-not $n) { return $false }
  if (@($n.peerIps) -contains $Src) { return $true }
  if (-not $n.share) { return $false }
  try {
    $size = [uint64][Math]::Pow(2, 32 - [int]$n.prefix)
    return [Math]::Floor((Get-IPv4Number $Src) / $size) -eq [Math]::Floor((Get-IPv4Number $n.ip) / $size)
  } catch { return $false }
}

function Send-PeerUpdates {
  $n = $NetInfo
  if (-not $n) { return }
  $targets = @()
  if ($n.share) { $targets += Get-Broadcast $n.ip ([int]$n.prefix) }
  $targets += @($n.peerIps)
  if (-not $targets.Count) { return }
  if (-not $Peer.tx) { $Peer.tx = New-Object Net.Sockets.UdpClient; $Peer.tx.EnableBroadcast = $true }
  $nowMs = Get-UnixMs
  foreach ($kv in @($Sessions.GetEnumerator() | Where-Object { $nowMs - $_.Value.last -lt $ReplayMaxAgeMs })) {
    $evs = New-Object 'Collections.Generic.List[object]'
    $b = $kv.Value.busy
    if ($b -and -not $kv.Value.recent.Contains($b)) { $evs.Add($b) }
    $evs.AddRange($kv.Value.recent)
    $list = @(foreach ($e in $evs) { [ordered]@{ t = [long]$e.t; ev = (Limit-Text $e.ev 8); dir = (Limit-Text $e.dir 24); tool = (Limit-Text $e.tool 16); what = (Limit-Text $e.what 40) } })
    $pkt = $Utf8.GetBytes((ConvertTo-HwJson ([ordered]@{ v = 1; pc = $env:COMPUTERNAME; sid = $kv.Key; title = [string]$Titles[$kv.Key]; ev = $list })))
    foreach ($t in $targets) { try { $null = $Peer.tx.Send($pkt, $pkt.Length, $t, $PeerPort) } catch {} }
  }
}

function Add-PeerSession($j) {
  # (Not "$host": that's PowerShell's own.)
  $pc = Limit-Text $j.pc 15
  $sid = Limit-Text $j.sid 6
  if (-not $pc -or -not $sid -or $pc -eq $env:COMPUTERNAME) { return }
  $ps = $PeerSessions[$sid]
  if (-not $ps) { $ps = @{ pc = $pc; title = ''; events = (New-Object 'Collections.Generic.List[object]') }; $PeerSessions[$sid] = $ps }
  $ps.pc = $pc; $ps.heard = Get-Ms
  $Peer.pcs[$pc] = Get-Ms
  $title = Limit-Text $j.title 48
  if ($title -and $title -cne $ps.title) { $ps.title = $title; Send-HwLine (Format-TitleLine $sid $title) }
  $nowMs = Get-UnixMs
  foreach ($e in @($j.ev)) {
    if (-not $e.ev -or $null -eq $e.t) { continue }
    if (-not $PeerSeen.Add("$sid|$($e.t)|$($e.ev)|$($e.tool)|$($e.what)")) { continue }   # already passed on
    $ev = @{ t = [long]$e.t; ev = [string]$e.ev; sid = $sid; dir = [string]$e.dir; tool = [string]$e.tool; what = [string]$e.what; pc = $pc }
    $ps.events.Add($ev)
    while ($ps.events.Count -gt 8) { $ps.events.RemoveAt(0) }
    Send-HwLine (Format-ClaudeLine $ev $nowMs)
  }
  if ($PeerSeen.Count -gt 5000) { $PeerSeen.Clear() }   # the board ignores repeats anyway
}

function Receive-PeerUpdates {
  # Listen only where sharing happens (home network, WireGuard peers): opening
  # a listener is what makes Windows Firewall ask about PowerShell, and on a
  # work or public network there's nothing to hear anyway.
  $want = [bool]($NetInfo -and ($NetInfo.share -or @($NetInfo.peerIps).Count))
  if (-not $want) {
    if ($Peer.rx) { try { $Peer.rx.Close() } catch {}; $Peer.rx = $null }
    $Peer.rxFailed = $false
    return
  }
  if (-not $Peer.rx -and -not $Peer.rxFailed) {
    try {
      $u = New-Object Net.Sockets.UdpClient
      $u.ExclusiveAddressUse = $false
      $u.Client.SetSocketOption([Net.Sockets.SocketOptionLevel]::Socket, [Net.Sockets.SocketOptionName]::ReuseAddress, $true)
      $u.Client.Bind((New-Object Net.IPEndPoint ([Net.IPAddress]::Any), $PeerPort))
      $Peer.rx = $u
    } catch { $Peer.rxFailed = $true; Write-HwLog "Can't listen for other PCs on UDP $PeerPort ($($_.Exception.Message))." -Always }
  }
  $u = $Peer.rx
  if (-not $u) { return }
  for ($k = 0; $k -lt 50 -and $u.Available -gt 0; $k++) {
    $from = New-Object Net.IPEndPoint ([Net.IPAddress]::Any), 0
    try { $data = $u.Receive([ref]$from) } catch { break }
    if (-not (Test-PeerSource ([string]$from.Address))) { continue }   # only from home or WireGuard peers
    try { $j = ConvertFrom-Json ($Utf8.GetString($data)) } catch { continue }
    if ($j.v -eq 1) { Add-PeerSession $j }
  }
}

function Update-Peers([long]$now) {
  Receive-PeerUpdates
  if ($now -ge $Due.peers) { $Due.peers = $now + 5000; Send-PeerUpdates }
}

# ------------------------------------------------------------------ the board's Security log
# Things worth knowing later, sent as "@event {at, m, src, t}" (m: 1 ok, 2
# warning, 3 problem, 4 note). The board keeps them in its flash. This side
# keeps the last 60 and sends the last week's again on every connect, so what
# happened while the board was unplugged still reaches it (it drops repeats).
$SecEvents = $null

function Format-LocalTime([long]$UnixMs, [string]$Fmt) {
  [DateTimeOffset]::FromUnixTimeMilliseconds($UnixMs).LocalDateTime.ToString($Fmt, $Inv)
}

function Read-SecEvents {
  $script:SecEvents = New-Object 'Collections.Generic.List[object]'
  try {
    if ([IO.File]::Exists($SecEventsPath)) {
      $saved = ConvertFrom-Json ([IO.File]::ReadAllText($SecEventsPath, $Utf8))   # (5.1 returns a JSON list as one item: foreach unrolls it)
      foreach ($x in $saved) {
        if ($x -and $x.at -and $x.t) { $SecEvents.Add([ordered]@{ at = [long]$x.at; m = [int]$x.m; src = [string]$x.src; t = [string]$x.t }) }
      }
    }
  } catch { Write-HwLog "Reading security-events.json: $($_.Exception.Message)" -Key 'secev' }
}

function Format-SecEventLine($e) { '@event ' + (ConvertTo-HwJson $e) }

function Add-SecEvent([int]$Mark, [string]$Src, [string]$Text) {
  if ($null -eq $SecEvents) { Read-SecEvents }
  $e = [ordered]@{ at = (Get-UnixMs); m = $Mark; src = (Limit-Text $Src 10); t = (Limit-Text $Text 150) }
  $SecEvents.Add($e)
  while ($SecEvents.Count -gt 60) { $SecEvents.RemoveAt(0) }
  try { [IO.File]::WriteAllText($SecEventsPath, (ConvertTo-Json $SecEvents.ToArray() -Depth 3 -Compress), $Utf8) }
  catch { Write-HwLog "Writing security-events.json: $($_.Exception.Message)" -Key 'secev-w' }
  Write-HwLog "Security log: $($e.t)" -Always
  Send-HwLine (Format-SecEventLine $e)
}

function Send-SecEvents {
  if ($null -eq $SecEvents) { Read-SecEvents }
  $since = (Get-UnixMs) - 7 * 86400000L
  foreach ($e in @($SecEvents | Where-Object { $_.at -ge $since })) { Send-HwLine (Format-SecEventLine $e) }
}

# ------------------------------------------------------------------ internet health
# Every 5 s, in a runspace of its own (pings can take a second): a ping to two
# public DNS services (1.1.1.1, 8.8.8.8) for the internet, and, only on a
# network you confirmed as yours, one to the router (if it ignores pings and
# is this PC's DNS server, a DNS question to it instead). The router answering
# while the internet doesn't = your provider's side; neither = WiFi or router.
$InetCfg = [hashtable]::Synchronized(@{ gw = ''; gwDns = $false; stop = $false })
$InetQueue = New-Object 'Collections.Concurrent.ConcurrentQueue[object]'
$Inet = @{ ps = $null; handle = $null; samples = (New-Object 'Collections.Generic.List[object]'); last = $null
  state = ''; since = 0L; blame = ''; med = -1; down = 0; gwEver = $false; outageAt = 0L; outageBlame = ''; lastDownAt = 0L }
$InetScript = {
  param($Cfg, $Out)
  $ErrorActionPreference = 'SilentlyContinue'
  $ping = New-Object Net.NetworkInformation.Ping
  function Get-PingMs([string]$Ip) {
    try { $p = $ping.Send($Ip, 1500); if ($p.Status -eq 'Success') { return [int][Math]::Max(1, $p.RoundtripTime) } } catch {}
    -1
  }
  function Get-DnsMs([string]$Ip) {
    # "dns.google", type A: the router answers from its cache, so this times the trip there and back.
    $u = New-Object Net.Sockets.UdpClient
    try {
      $u.Client.ReceiveTimeout = 1500
      $q = [byte[]](0x48, 0x57, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 3, 100, 110, 115, 6, 103, 111, 111, 103, 108, 101, 0, 0, 1, 0, 1)
      $t = [Diagnostics.Stopwatch]::StartNew()
      $null = $u.Send($q, $q.Length, $Ip, 53)
      $ep = New-Object Net.IPEndPoint([Net.IPAddress]::Any, 0)
      $a = $u.Receive([ref]$ep)
      if ($a.Length -ge 12 -and $a[0] -eq 0x48 -and $a[1] -eq 0x57) { return [int][Math]::Max(1, $t.ElapsedMilliseconds) }
    } catch {} finally { $u.Close() }
    -1
  }
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $next = 0L
  while (-not $Cfg.stop) {
    $now = $sw.ElapsedMilliseconds
    if ($now -lt $next) { [Threading.Thread]::Sleep([int][Math]::Min(250, $next - $now)); continue }
    $next = $now + 5000
    $r = @{ t = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds(); up = [Net.NetworkInformation.NetworkInterface]::GetIsNetworkAvailable()
      gw = -2; by = ''; net = -1 }
    if ($r.up) {
      $a = Get-PingMs '1.1.1.1'; $b = Get-PingMs '8.8.8.8'
      $r.net = if ($a -gt 0 -and $b -gt 0) { [Math]::Min($a, $b) } elseif ($a -gt 0) { $a } else { $b }
      $gw = [string]$Cfg.gw
      if ($gw) {
        $r.gw = Get-PingMs $gw; $r.by = 'p'
        if ($r.gw -lt 0 -and $Cfg.gwDns) { $r.gw = Get-DnsMs $gw; $r.by = 'd' }
      }
    }
    $Out.Enqueue($r)
    $x = $null
    while ($Out.Count -gt 50) { $null = $Out.TryDequeue([ref]$x) }
  }
}

function Get-BlameText([string]$Blame) {
  switch ($Blame) {
    'isp' { 'the router answered, the internet didn''t: your provider''s side' }
    'local' { 'the router didn''t answer either: WiFi or the router itself' }
    default { 'router not checked (confirm this network as yours to tell WiFi from provider)' }
  }
}

function Get-Median($Values) {
  $v = @($Values | Sort-Object)
  if (-not $v.Count) { return -1 }
  [int]$v[[int][Math]::Floor($v.Count / 2)]
}

function Add-InetSample($x) {
  $Inet.samples.Add($x)
  while ($Inet.samples.Count -gt 60) { $Inet.samples.RemoveAt(0) }   # 5 minutes
  $Inet.last = $x
  if ($x.gw -gt 0) { $Inet.gwEver = $true }
  if ($x.up -and $x.net -lt 0) { $Inet.down++; $Inet.lastDownAt = [long]$x.t } else { $Inet.down = 0 }
  $recent = @($Inet.samples | Select-Object -Last 12)               # the last minute
  $okMs = @($recent | Where-Object { $_.net -gt 0 } | ForEach-Object { [int]$_.net })
  $Inet.med = Get-Median $okMs
  $lost = if ($recent.Count) { 1.0 - $okMs.Count / $recent.Count } else { 0.0 }
  # The router leg counts once the router has answered at least once here.
  $tried = @($recent | Where-Object { $_.gw -ne -2 })
  $judged = $Inet.gwEver -and $x.gw -ne -2 -and $tried.Count
  $state = 'ok'; $blame = ''
  if (-not $x.up) { $state = 'offline' }
  elseif ($Inet.down -ge 3) {
    $state = 'down'
    $last3 = @($tried | Select-Object -Last 3)
    $blame = if (-not $judged) { '?' } elseif (-not @($last3 | Where-Object { $_.gw -gt 0 }).Count) { 'local' } else { 'isp' }
  } elseif ($recent.Count -ge 6 -and ($lost -ge 0.2 -or $Inet.med -gt 200)) {
    $state = 'slow'
    if (-not $judged) { $blame = '?' }
    else {
      $gOk = @($tried | Where-Object { $_.gw -gt 0 } | ForEach-Object { [int]$_.gw })
      $blame = if ($gOk.Count / $tried.Count -lt 0.8 -or (Get-Median $gOk) -gt 60) { 'local' } else { 'isp' }
    }
  }
  if ($state -ne $Inet.state) { $Inet.state = $state; $Inet.since = [long]$x.t }
  $Inet.blame = $blame
  # An outage worth logging: 30 s without the internet while the PC was connected.
  if ($state -eq 'down' -and $Inet.down -ge 6 -and -not $Inet.outageAt) {
    $Inet.outageAt = [long]$x.t - 30000; $Inet.outageBlame = $blame
    Add-SecEvent 3 'internet' "Internet DOWN since $(Format-LocalTime $Inet.outageAt 'HH:mm'): $(Get-BlameText $blame)"
  } elseif ($state -ne 'down' -and $Inet.outageAt) {
    $end = if ($state -eq 'offline') { $Inet.lastDownAt } else { [long]$x.t }
    $mins = [Math]::Max(1, [int][Math]::Round(($end - $Inet.outageAt) / 60000.0))
    Add-SecEvent 2 'internet' "Internet was down $(Format-LocalTime $Inet.outageAt 'HH:mm')-$(Format-LocalTime $end 'HH:mm') ($mins min): $(Get-BlameText $Inet.outageBlame)"
    $Inet.outageAt = 0L
  }
  if ($S.port -or $DryRun) { Send-InetLine }
}

function Send-InetLine {
  $x = $Inet.last
  if (-not $x) { return }
  $all = $Inet.samples.ToArray()   # (@() of a List fails in Windows PowerShell 5.1)
  $loss = if ($all.Count) { [int][Math]::Round(100.0 * @($all | Where-Object { $_.up -and $_.net -lt 0 }).Count / $all.Count) } else { 0 }
  $gt = @($all | Where-Object { $_.gw -ne -2 })
  $gloss = if ($gt.Count) { [int][Math]::Round(100.0 * @($gt | Where-Object { $_.gw -lt 0 }).Count / $gt.Count) } else { -1 }
  $sig = if ($NetInfo -and $null -ne $NetInfo.sig) { [int]$NetInfo.sig } else { -1 }
  Send-HwLine ('@inet ' + (ConvertTo-HwJson ([ordered]@{
          s = $Inet.state; b = $Inet.blame; for = [long][Math]::Max(0, ((Get-UnixMs) - $Inet.since) / 1000)
          net = [int]$x.net; gw = [int]$x.gw; by = [string]$x.by; med = [int]$Inet.med; loss = $loss; gloss = $gloss
          gwok = [int]$Inet.gwEver; sig = $sig })))
}

function Update-Inet {
  if (-not $Inet.ps) {
    $ps = [powershell]::Create()
    $null = $ps.AddScript($InetScript.ToString()).AddArgument($InetCfg).AddArgument($InetQueue)
    $Inet.ps = $ps; $Inet.handle = $ps.BeginInvoke()
  } elseif ($Inet.handle.IsCompleted) {
    Write-HwLog 'The internet check stopped; restarting it.' -Key 'inet-restart'
    try { $Inet.ps.Dispose() } catch {}
    $Inet.ps = $null
    return
  }
  # The router leg only on a network you confirmed as yours: it sends to a device there.
  $n = $NetInfo
  $gw = if ($n -and $n.trusted -and $n.gw) { [string]$n.gw } else { '' }
  if ($InetCfg.gw -ne $gw) {
    $InetCfg.gwDns = [bool]($gw -and @($n.dns) -contains $gw)
    $InetCfg.gw = $gw
    $Inet.gwEver = $false
  }
  $x = $null
  while ($InetQueue.TryDequeue([ref]$x)) { Add-InetSample $x }
}

# ------------------------------------------------------------------ PC watch: what sneaks onto this PC
# In the background: present devices that can type (a "BadUSB" stick poses as
# a keyboard and types commands) and network adapters (a USB gadget posing as
# one can redirect traffic) every minute and whenever Windows reports a device
# change; startup programs, administrators, user accounts and trusted root
# certificates every minute; scheduled tasks and services every 5 minutes.
# The first look at each kind learns what's normal. Anything new after that
# waits in "pending" (PC security on the board, first) until accepted there.
# Only reads: no admin rights, nothing changed.
$PcWatch = $null   # @{ known = @{ id = first seen (ms) }; pending = @{ id = @{ first; mark; text } }; seeded = @{ kind = 1 } }
$PcWatchScript = {
  param([bool]$Medium, [bool]$Full)
  $ErrorActionPreference = 'SilentlyContinue'
  $r = @{}
  $r.dev = @(Get-CimInstance Win32_PnPEntity -Filter "PNPClass='Keyboard' OR PNPClass='Net'" |
      ForEach-Object { , @([string]$_.PNPClass, [string]$_.PNPDeviceID, [string]$_.Name) })
  if ($Medium) {
    $r.run = @(foreach ($k in 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run', 'HKCU:\Software\Microsoft\Windows\CurrentVersion\RunOnce',
        'HKLM:\Software\Microsoft\Windows\CurrentVersion\Run', 'HKLM:\Software\Microsoft\Windows\CurrentVersion\RunOnce',
        'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Run', 'HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\RunOnce') {
        $item = Get-Item $k
        if ($item) { foreach ($nm in $item.GetValueNames()) { if ($nm) { , @("$k\$nm", [string]$nm, [string]$item.GetValue($nm)) } } } })
    $r.folder = @(foreach ($d in [Environment]::GetFolderPath('Startup'), [Environment]::GetFolderPath('CommonStartup')) {
        if ($d) { Get-ChildItem -LiteralPath $d -File | Where-Object { $_.Name -ne 'desktop.ini' } | ForEach-Object { , @($_.FullName, $_.BaseName) } } })
    $grp = (New-Object Security.Principal.SecurityIdentifier 'S-1-5-32-544').Translate([Security.Principal.NTAccount]).Value.Split('\')[-1]
    $r.admins = @(([ADSI]"WinNT://./$grp,group").Invoke('Members') | ForEach-Object {
        ([string]$_.GetType().InvokeMember('AdsPath', 'GetProperty', $null, $_, $null)) -replace '^WinNT://', '' })
    $kids = ([ADSI]"WinNT://$env:COMPUTERNAME").Children
    $null = $kids.SchemaFilter.Add('user')
    $r.users = @($kids | ForEach-Object { [string]$_.Name })
    # Windows downloads roots from Microsoft's list by itself; those also sit in AuthRoot.
    $auth = @{}; foreach ($c in Get-ChildItem Cert:\LocalMachine\AuthRoot) { $auth[$c.Thumbprint] = 1 }
    $r.roots = @(foreach ($st in 'Cert:\CurrentUser\Root', 'Cert:\LocalMachine\Root') {
        Get-ChildItem $st | ForEach-Object { , @([string]$_.Thumbprint, [string]$_.Subject, [bool]$auth[$_.Thumbprint]) } })
  }
  if ($Full) {
    $r.tasks = @(Get-ScheduledTask | ForEach-Object {
        $exe = @($_.Actions | ForEach-Object { [string]$_.Execute } | Where-Object { $_ }) | Select-Object -First 1
        , @("$($_.TaskPath)$($_.TaskName)", [string]$_.TaskName, [string]$exe) })
    $r.svc = @(Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Services' | ForEach-Object {
        $t = [int]$_.GetValue('Type', 0)
        # Programs run as services (not drivers, not the per-login copies Windows names with a random suffix).
        if (($t -band 0x30) -and -not ($t -band 0xC0)) { , @([string]$_.PSChildName, [string]$_.GetValue('DisplayName', ''), [string]$_.GetValue('ImagePath', '')) } })
  }
  $r
}

function Read-PcWatch {
  $h = $null
  try { if ([IO.File]::Exists($PcWatchPath)) { $h = ConvertTo-Hashtable (ConvertFrom-Json ([IO.File]::ReadAllText($PcWatchPath, $Utf8))) } }
  catch { Write-HwLog "Reading pcwatch.json: $($_.Exception.Message)" -Key 'pcw' }
  if (-not ($h -is [hashtable])) { $h = @{} }
  foreach ($k in 'known', 'pending', 'seeded') { if (-not ($h[$k] -is [hashtable])) { $h[$k] = @{} } }
  $script:PcWatch = $h
}

function Save-PcWatch {
  try { [IO.File]::WriteAllText($PcWatchPath, (ConvertTo-Json $PcWatch -Depth 5 -Compress), $Utf8) }
  catch { Write-HwLog "Writing pcwatch.json: $($_.Exception.Message)" -Key 'pcw-w' }
}

function Get-ExeName([string]$Cmd) {
  $Cmd = [Environment]::ExpandEnvironmentVariables($Cmd)
  if ($Cmd -match '(?i)([^\\/"]+\.(?:exe|bat|cmd|ps1|vbs|js|com|scr|lnk|dll))') { return $Matches[1] }
  Limit-Text $Cmd 30
}

function Test-InWindows([string]$Cmd) {
  $c = [Environment]::ExpandEnvironmentVariables($Cmd).Trim('"', ' ')
  $c -like "$env:windir\*" -or $c -like 'System32\*' -or $c -like '\SystemRoot\*'
}

# Our own login entry, exactly as install-companion.ps1 writes it: PC watch doesn't ask about it.
$OwnRunId  = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run\HomeWatch companion'
$OwnRunCmd = '"{0}" -WindowStyle Hidden -NoProfile -ExecutionPolicy Bypass -File "{1}"' -f (Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'), $PSCommandPath

function Get-PcWatchItems($r) {
  # kind -> items @(id, mark, text). Mark 0 = Windows' own, accepted without asking.
  $out = @{}
  $add = { param($kind, $id, $mark, $text) if ($null -eq $out[$kind]) { $out[$kind] = New-Object Collections.Generic.List[object] }; $out[$kind].Add(@($id, $mark, $text)) }
  if ($null -ne $r.dev) {
    $out.dev = New-Object Collections.Generic.List[object]   # an empty list still counts as looked at
    foreach ($d in @($r.dev)) {
      $did = [string]$d[1]; $name = Limit-Text $d[2] 36
      $usb = if ($did -match '(?i)VID_([0-9A-F]{4}).*?PID_([0-9A-F]{4})') { "$($Matches[1]):$($Matches[2])".ToLower() } else { '' }
      $key = if ($usb) { $usb } else { (@($did -split '\\') | Select-Object -First 2) -join '\' }
      if ($d[0] -eq 'Keyboard') {
        & $add 'dev' "kbd:$key" 2 "a device that can type: $name$(if ($usb) { " ($usb)" }). Not yours? Unplug it: USB sticks can pose as keyboards and type commands."
      } else {
        & $add 'dev' "net:$key|$name" 2 "a network adapter: $name. A VPN, dongle, dock or phone? Then accept it; otherwise a gadget may be redirecting traffic."
      }
    }
  }
  if ($null -ne $r.run) {
    $out.run = New-Object Collections.Generic.List[object]
    foreach ($x in @($r.run)) {
      if ($x[0] -eq $OwnRunId -and $x[2] -eq $OwnRunCmd) { continue }   # the companion itself (same name AND command)
      $exe = Limit-Text (Get-ExeName $x[2]) 28
      & $add 'run' "run:$($x[0])|$exe" 2 "$(Limit-Text $x[1] 30) starts with Windows ($exe). Installed something? Accept it. If not, look it up: malware hides here."
    }
    foreach ($x in @($r.folder)) {
      & $add 'run' "folder:$($x[0])" 2 "$(Limit-Text $x[1] 30) is in the Startup folder (starts at login). Yours? Accept it; if not, look it up."
    }
  }
  if ($null -ne $r.admins) {
    $out.admins = New-Object Collections.Generic.List[object]
    foreach ($x in @($r.admins)) { & $add 'admins' "admin:$x" 3 "$(Limit-Text $x 40) became an administrator. Not you? That's how attackers take over a PC." }
  }
  if ($null -ne $r.users) {
    $out.users = New-Object Collections.Generic.List[object]
    foreach ($x in @($r.users)) { & $add 'users' "user:$x" 2 "a new user account: $(Limit-Text $x 30). Not yours? Remove it in Settings > Accounts." }
  }
  if ($null -ne $r.roots) {
    $out.roots = New-Object Collections.Generic.List[object]
    foreach ($x in @($r.roots)) {
      $who = Get-CertName ([string]$x[1])
      & $add 'roots' "root:$($x[0])" $(if ($x[2]) { 0 } else { 3 }) "a trusted root certificate: $(Limit-Text $who 36). Its owner can read this PC's HTTPS. Fiddler or antivirus? Fine. Otherwise remove it (certmgr)."
    }
  }
  if ($null -ne $r.tasks) {
    $out.tasks = New-Object Collections.Generic.List[object]
    foreach ($x in @($r.tasks)) {
      $own = $x[0] -like '\Microsoft\Windows\*' -and (-not $x[2] -or (Test-InWindows $x[2]))
      # Windows' tips and notification tasks: no program, recreated under new numbered names every few hours.
      if ($x[0] -like '\SoftLanding\*' -and -not $x[2]) { $own = $true }
      $exe = if ($x[2]) { Limit-Text (Get-ExeName $x[2]) 28 } else { 'a Windows component' }
      & $add 'tasks' "task:$($x[0])" $(if ($own) { 0 } else { 2 }) "a scheduled task: $(Limit-Text $x[1] 34), runs $exe. Installed something? Accept it; otherwise look it up."
    }
  }
  if ($null -ne $r.svc) {
    $out.svc = New-Object Collections.Generic.List[object]
    foreach ($x in @($r.svc)) {
      $disp = if ($x[1] -and $x[1] -notlike '@*') { $x[1] } else { $x[0] }
      $exe = Limit-Text (Get-ExeName $x[2]) 28
      $inWin = Test-InWindows $x[2]
      & $add 'svc' "svc:$($x[0])|$exe" $(if ($inWin) { 4 } else { 2 }) "a service: $(Limit-Text $disp 34) ($exe).$(if ($inWin) { ' In Windows'' own folder: normal after an update.' } else { ' Installed something? Accept it; otherwise look it up.' })"
    }
  }
  $out
}

function Update-PcWatch($r) {
  if ($null -eq $PcWatch) { Read-PcWatch }
  $now = Get-UnixMs
  $changed = $false
  $items = Get-PcWatchItems $r
  foreach ($kind in @($items.Keys)) {
    $seed = -not $PcWatch.seeded[$kind]
    foreach ($it in $items[$kind]) {
      $id = [string]$it[0]; $mark = [int]$it[1]
      if ($PcWatch.known.ContainsKey($id) -or $PcWatch.pending.ContainsKey($id)) { continue }
      if ($seed -or $mark -eq 0) { $PcWatch.known[$id] = $now; $changed = $true; continue }
      $PcWatch.pending[$id] = @{ first = $now; mark = $mark; text = [string]$it[2] }
      $changed = $true
      if ($mark -in 2, 3) { $S.pcwSeq++ }   # opens PC security on the board; 4 is only a note
      Add-SecEvent $mark 'pc' "New on this PC: $((([string]$it[2]) -split '\. ')[0])"
    }
    if ($seed) {
      $PcWatch.seeded[$kind] = 1; $changed = $true
      Write-HwLog "PC watch: learned what's normal for $kind ($($items[$kind].Count))." -Always
    }
  }
  if ($PcWatch.known.Count -gt 3000) { Write-HwLog "PC watch knows $($PcWatch.known.Count) items." -Key 'pcw-big' }
  if ($changed) { Save-PcWatch; Send-NetLines }
}

function Approve-PcWatch {
  if ($null -eq $PcWatch) { Read-PcWatch }
  $n = $PcWatch.pending.Count
  if (-not $n) { return }
  $now = Get-UnixMs
  foreach ($id in @($PcWatch.pending.Keys)) { $PcWatch.known[$id] = $now }
  $PcWatch.pending = @{}
  Save-PcWatch
  Write-HwLog "Accepted $n new thing$(if ($n -ne 1) { 's' }) on this PC as yours." -Always
  Send-NetLines
}

function Update-PcWatchJobs([long]$now) {
  # Windows reports device changes (a USB stick plugged in): look a second later.
  if ($S.devEvents -and $now -ge $Due.devEv) {
    $Due.devEv = $now + $(if ($S.port) { 1000 } else { 250 })   # no board: notice one plugged in quickly
    if (Get-Event -SourceIdentifier 'hwDevChange' -ErrorAction Ignore) {
      Remove-Event -SourceIdentifier 'hwDevChange' -ErrorAction Ignore
      if ($Due.pcw -gt $now + 1500) { $Due.pcw = $now + 1500 }
      if (-not $S.port -or $S.link -eq 'pc') {   # maybe the board: look for it now (it takes over from the PC version)
        $S.huntUntil = $now + 10000; $Due.search = $now; $S.busyPort = $null
      }
    }
  }
  $res = Receive-Bg 'pcw' 120000
  if ($null -ne $res) {
    $r = $res | Where-Object { $_ -is [hashtable] } | Select-Object -First 1
    if ($r) { Update-PcWatch $r }
  }
  if (-not $Bg.pcw -and $now -ge $Due.pcw) {
    $Due.pcw = $now + 60000
    $full = $now -ge $Due.pcwFull
    if ($full) { $Due.pcwFull = $now + 300000 }
    $medium = $full -or $now -ge $Due.pcwMed
    if ($medium) { $Due.pcwMed = $now + 60000 }
    $null = Start-Bg 'pcw' $PcWatchScript @($medium, $full)
  }
}

function Start-DeviceEvents {
  # Device arrivals and removals, from Windows (no polling); the event only says "look now".
  try {
    $null = Register-WmiEvent -Query 'SELECT * FROM Win32_DeviceChangeEvent WHERE EventType = 2' -SourceIdentifier 'hwDevChange' -ErrorAction Stop
    $S.devEvents = $true
  } catch { Write-HwLog "Device-change events unavailable ($($_.Exception.Message)); checking every minute instead." -Always }
}

# ------------------------------------------------------------------ bring a Claude session's window to the front
$Win32Ready = $false

function Invoke-Focus([string]$Sid) {
  # The session's process id is in its status file; its window belongs to the
  # first program up its parent chain that has one (Windows Terminal, VS Code,
  # the Claude app...). With several tabs in one window, the window comes forward, not the tab.
  $procId = 0
  if ($Sid -and [IO.Directory]::Exists($SessionsDir)) {
    foreach ($f in [IO.Directory]::GetFiles($SessionsDir, '*.json')) {
      $j = $null
      try { $j = ConvertFrom-Json ([IO.File]::ReadAllText($f, $Utf8)) } catch { continue }
      if ($j -and ([string]$j.sessionId).StartsWith($Sid) -and $j.pid) { $procId = [int]$j.pid; break }
    }
  }
  if (-not $procId) { Send-ToolStatus 'focus' 'error' 'Not running on this PC'; return }
  $win = $null; $id = $procId
  for ($i = 0; $i -lt 10 -and $id -gt 4; $i++) {
    $p = Get-Process -Id $id -ErrorAction SilentlyContinue
    if (-not $p) { break }
    if ($p.MainWindowHandle -ne [IntPtr]::Zero) { $win = $p; break }
    $id = [int](Get-CimInstance Win32_Process -Filter "ProcessId=$id" -ErrorAction SilentlyContinue).ParentProcessId
  }
  if (-not $win) { Send-ToolStatus 'focus' 'error' 'Found no window for it'; return }
  try {
    if (-not $script:Win32Ready) {
      Add-Type -Namespace HomeWatch -Name Win -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
[DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
[DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
'@
      $script:Win32Ready = $true
    }
    $h = $win.MainWindowHandle
    if ([HomeWatch.Win]::IsIconic($h)) { $null = [HomeWatch.Win]::ShowWindow($h, 9) }   # restore if minimized
    # Windows lets a program in the background bring a window forward only
    # right after a key press: a tap of Alt (nothing else is typed).
    [HomeWatch.Win]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero)
    [HomeWatch.Win]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
    $null = [HomeWatch.Win]::SetForegroundWindow($h)
    $ok = [HomeWatch.Win]::GetForegroundWindow() -eq $h
    $what = Limit-Text $(if ($win.MainWindowTitle) { $win.MainWindowTitle } else { $win.ProcessName }) 40
    if ($ok) { Send-ToolStatus 'focus' 'done' "In front: $what" }
    else { Send-ToolStatus 'focus' 'error' 'Windows kept it behind' }
    Write-HwLog "Focus request for session $Sid -> $($win.ProcessName) ($($win.Id)): $(if ($ok) { 'in front' } else { 'refused' })." -Always
  } catch {
    Send-ToolStatus 'focus' 'error' 'Failed'
    Write-HwLog "Focus request: $($_.Exception.Message)" -Key 'focus'
  }
}

# ------------------------------------------------------------------ PC health
# Every 10 minutes, in the background, reading only: free space on each drive,
# each disk's own health verdict, how much charge the laptop battery still
# holds compared with when it was new (Windows' battery report), whether
# Windows waits for a restart, and how long since the last one. Sent as
# findings ("health") for the PC health pages of the board's PC dashboard.
$HealthScript = {
  $ErrorActionPreference = 'SilentlyContinue'
  $r = @{}
  $r.drives = @(Get-CimInstance Win32_LogicalDisk -Filter 'DriveType=3' | ForEach-Object { , @([string]$_.DeviceID, [double]$_.FreeSpace, [double]$_.Size) })
  $r.disks = @(Get-PhysicalDisk | ForEach-Object { , @([string]$_.FriendlyName, [string]$_.MediaType, [string]$_.HealthStatus, [string](@($_.OperationalStatus) -join ', ')) })
  $o = Join-Path $env:TEMP "homewatch-battery-$PID.xml"
  $null = & powercfg /batteryreport /xml /output $o 2>&1
  if (Test-Path $o) {
    try {
      [xml]$x = Get-Content $o -Raw
      $b = @($x.BatteryReport.Batteries.Battery)[0]
      if ($b -and [double]$b.DesignCapacity -gt 0) { $r.bat = @([double]$b.DesignCapacity, [double]$b.FullChargeCapacity, [int]$b.CycleCount) }
    } catch {}
    Remove-Item $o -Force
  }
  $r.reboot = (Test-Path 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\WindowsUpdate\Auto Update\RebootRequired') -or
              (Test-Path 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Component Based Servicing\RebootPending')
  $r
}

function Complete-Health($r) {
  $f = New-Object Collections.Generic.List[object]
  foreach ($d in @($r.drives)) {
    $free = [double]$d[1] / 1GB; $size = [double]$d[2] / 1GB
    if ($size -le 0) { continue }
    $pct = 100 * $free / $size
    $txt = "Drive $($d[0]) $([Math]::Round($free)) GB free of $([Math]::Round($size)) GB"
    if ($free -lt 5 -or $pct -lt 5) { $f.Add(@(3, "$txt. Almost full: Windows can't update and programs fail. Free some space (Settings > System > Storage).")) }
    elseif ($free -lt 20 -or $pct -lt 12) { $f.Add(@(2, "$txt. Getting full: Storage Sense or Disk Cleanup can free space.")) }
    else { $f.Add(@(1, $txt)) }
  }
  foreach ($d in @($r.disks)) {
    $name = Limit-Text $d[0] 30; $kind = if ($d[1] -and $d[1] -ne 'Unspecified') { "$($d[1]) " } else { '' }
    switch ($d[2]) {
      'Healthy' { $f.Add(@(1, "$kind$name says it's healthy")) }
      'Warning' { $f.Add(@(2, "$kind$name reports a WARNING ($($d[3])). Back up your files soon; the disk may be wearing out.")) }
      'Unhealthy' { $f.Add(@(3, "$kind$name reports it's UNHEALTHY ($($d[3])). Back up your files now and plan to replace it.")) }
      default { $f.Add(@(4, "$kind$name`: health unknown")) }
    }
  }
  if ($r.bat) {
    $wear = [int][Math]::Round(100 * [double]$r.bat[1] / [double]$r.bat[0])
    $cyc = if ([int]$r.bat[2] -gt 0) { ", $($r.bat[2]) charge cycles" } else { '' }
    if ($wear -ge 80) { $f.Add(@(1, "Laptop battery holds $([Math]::Min($wear, 100))% of the charge it held new$cyc")) }
    elseif ($wear -ge 60) { $f.Add(@(4, "Laptop battery holds $wear% of the charge it held new${cyc}: normal wear, it runs shorter than it used to.")) }
    else { $f.Add(@(2, "Laptop battery is worn: it holds only $wear% of the charge it held new$cyc. Consider a replacement.")) }
  }
  if ($r.reboot) { $f.Add(@(2, 'Windows is waiting for a restart to finish installing updates. Restart when you can.')) }
  if ($S.boot) {
    $days = [int]([DateTime]::Now - $S.boot).TotalDays
    if ($days -ge 14) { $f.Add(@(4, "Running for $days days without a restart. A restart finishes updates and frees memory.")) }
    else { $f.Add(@(1, "Last restart $days day$(if ($days -ne 1) { 's' }) ago")) }
  }
  $S.health = $f
  if ($S.port -or $DryRun) { Send-Findings 'health' $f 0 -Quiet }
}

function Update-Health([long]$now) {
  $res = Receive-Bg 'health' 120000
  if ($null -ne $res) {
    $r = $res | Where-Object { $_ -is [hashtable] } | Select-Object -First 1
    if ($r) { Complete-Health $r }
  }
  if (-not $Bg.health -and $now -ge $Due.health) {
    $Due.health = $now + 600000
    $null = Start-Bg 'health' $HealthScript @()
  }
}

# ------------------------------------------------------------------ data use per network
# How much this PC sends and receives on each network, per day, from the
# network adapter's own byte counters (every 10 s), kept for two months in
# data-use.json. A network counts as a hotspot (a phone's data plan) when
# Windows calls it metered, when it's an iPhone hotspot (172.20.10.x), when its
# name looks like a phone's, or when you marked it on the board ("@req hotspot").
$DataUsePath = Join-Path $DataDir 'data-use.json'
$DataUse = $null
$DataCtr = @{ key = ''; ifIndex = -1; total = -1L; nic = $null; savedAt = 0L; dirty = $false; sentAt = 0L }

function Read-DataUse {
  $h = $null
  try { if ([IO.File]::Exists($DataUsePath)) { $h = ConvertTo-Hashtable (ConvertFrom-Json ([IO.File]::ReadAllText($DataUsePath, $Utf8))) } } catch {}
  if (-not ($h -is [hashtable])) { $h = @{} }
  if (-not ($h.nets -is [hashtable])) { $h.nets = @{} }
  $script:DataUse = $h
}

function Save-DataUse {
  try { [IO.File]::WriteAllText($DataUsePath, (ConvertTo-Json $DataUse -Depth 5 -Compress), $Utf8) } catch {}
  $DataCtr.dirty = $false; $DataCtr.savedAt = Get-Ms
}

function Test-Hotspot($n, $e) {
  if ($null -ne $e.hot) { return @([bool]$e.hot, 'you') }   # marked on the board
  if ($n.metered) { return @($true, 'metered') }
  if ($n.ip -like '172.20.10.*') { return @($true, 'iPhone') }
  if ($n.ssid -match "iPhone|Android|Galaxy|Pixel|Hotspot|Moto|OnePlus|Redmi|Xiaomi|'s Phone") { return @($true, 'name') }
  @($false, 'auto')
}

function Update-DataUse([long]$now) {
  $n = $NetInfo
  if (-not $n -or -not $n.key -or -not $n.ifIndex) { return }
  if ($null -eq $DataUse) { Read-DataUse }
  if ($DataCtr.ifIndex -ne $n.ifIndex -or -not $DataCtr.nic) {
    $DataCtr.nic = [Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces() |
      Where-Object { try { $_.GetIPProperties().GetIPv4Properties().Index -eq $n.ifIndex } catch { $false } } | Select-Object -First 1
    $DataCtr.ifIndex = $n.ifIndex; $DataCtr.total = -1L
  }
  if (-not $DataCtr.nic) { return }
  $st = $DataCtr.nic.GetIPStatistics()
  $total = [long]$st.BytesReceived + [long]$st.BytesSent
  if ($DataCtr.total -ge 0 -and $DataCtr.key -eq $n.key) {
    $delta = $total - $DataCtr.total
    if ($delta -lt 0 -or $delta -gt 10GB) { $delta = 0 }   # the counter restarted
    if ($delta -gt 0) {
      $e = $DataUse.nets[$n.key]
      if (-not $e) { $e = @{ name = $(if ($n.ssid) { $n.ssid } else { 'wired' }); days = @{} }; $DataUse.nets[$n.key] = $e }
      if (-not ($e.days -is [hashtable])) { $e.days = @{} }
      $day = [DateTime]::Now.ToString('yyyy-MM-dd', $Inv)
      $e.days[$day] = [long]$e.days[$day] + $delta
      $DataCtr.dirty = $true
    }
  }
  $DataCtr.total = $total; $DataCtr.key = $n.key
  if ($DataCtr.dirty -and (Get-Ms) - $DataCtr.savedAt -gt 60000) {
    $cut = [DateTime]::Now.AddDays(-62).ToString('yyyy-MM-dd', $Inv)
    foreach ($e in $DataUse.nets.Values) { foreach ($d in @($e.days.Keys)) { if ($d -lt $cut) { $e.days.Remove($d) } } }
    Save-DataUse
  }
  if (($S.port -or $DryRun) -and (Get-Ms) - $DataCtr.sentAt -ge 30000) { Send-DataLine }
}

function Send-DataLine {
  $DataCtr.sentAt = Get-Ms
  $n = $NetInfo
  if (-not $n -or -not $n.key -or $null -eq $DataUse) { return }
  $e = $DataUse.nets[$n.key]
  $hot = Test-Hotspot $n $e
  $now = [DateTime]::Now
  $mb = { param($b) [Math]::Round([double]$b / 1MB, 1) }
  $dayOf = { param($x, $d) if ($x -and $x.days -is [hashtable]) { [long]$x.days[$d.ToString('yyyy-MM-dd', $Inv)] } else { 0L } }
  $week = @(for ($k = 6; $k -ge 0; $k--) { & $mb (& $dayOf $e $now.AddDays(-$k)) })
  $month = $now.ToString('yyyy-MM', $Inv)
  $monthOf = { param($x) $t = 0L; if ($x -and $x.days -is [hashtable]) { foreach ($kv in $x.days.GetEnumerator()) { if ($kv.Key.StartsWith($month)) { $t += [long]$kv.Value } } }; $t }
  $top = @($DataUse.nets.GetEnumerator() | ForEach-Object { @{ name = [string]$_.Value.name; b = (& $monthOf $_.Value); hot = (Test-Hotspot @{ ssid = $_.Value.name } $_.Value)[0] } } |
      Where-Object { $_.b -gt 0 } | Sort-Object { $_.b } -Descending | Select-Object -First 4 |
      ForEach-Object { , @((Limit-Text $_.name 20), (& $mb $_.b), [int]$_.hot) })
  Send-HwLine ('@data ' + (ConvertTo-HwJson ([ordered]@{
          key = $n.keyHash; net = (Limit-Text $(if ($n.ssid) { $n.ssid } else { 'wired' }) 24); hot = [int]$hot[0]; how = $hot[1]
          today = (& $mb (& $dayOf $e $now)); month = (& $mb (& $monthOf $e)); week = $week; top = $top })))
}

function Set-Hotspot($j) {
  $n = $NetInfo
  if (-not $n -or -not $n.key -or [string]$j.key -ne $n.keyHash) { return }
  if ($null -eq $DataUse) { Read-DataUse }
  $e = $DataUse.nets[$n.key]
  if (-not $e) { $e = @{ name = $(if ($n.ssid) { $n.ssid } else { 'wired' }); days = @{} }; $DataUse.nets[$n.key] = $e }
  $e.hot = [bool]([int]$j.on)
  Save-DataUse
  Write-HwLog "Data meter: $($n.key) $(if ($e.hot) { 'counts' } else { "doesn't count" }) as a hotspot (set on the board)." -Always
  Send-DataLine
}

# ------------------------------------------------------------------ Claude usage today (token counts only)
# How much Claude work each session did today: the token counts Claude Code
# writes next to each reply in its transcripts (%USERPROFILE%\.claude\projects).
# Only the "usage" numbers, the message id (to count each reply once), the
# session id and the time are picked out of each line; the conversation
# itself is never kept, sent or logged.
$ProjectsDir = Join-Path $env:USERPROFILE '.claude\projects'
$Usage = @{ day = ''; offsets = @{}; msgs = @{}; sentAt = 0L; scanAt = 0L }

# ------------------------------------------------------------------ memory report
# Every 10 minutes, one line in companion.log: the process's memory, the .NET heap,
# live runspaces, and the companion's biggest and fastest-growing tables and lists
# (every script-level hashtable or list, and the collections one level inside them).
# Keeps an eye on the companion staying flat over days.
$MemRep = @{ at = 0L; start = $null; first = $true; privateMb = 0L; restartDay = '' }

function Get-CollectionSizes {
  $out = @{}
  foreach ($v in @(Get-Variable -Scope Script -ErrorAction SilentlyContinue)) {
    $x = $v.Value
    if ($null -eq $x -or $x -is [string] -or $v.Name -in 'MemRep', 'args', 'input', 'MyInvocation', 'PSBoundParameters') { continue }
    if ($x -is [Collections.ICollection]) {
      $out[$v.Name] = $x.Count
      if ($x -is [Collections.IDictionary]) {
        foreach ($k in @($x.Keys)) {
          $y = $x[$k]
          if ($y -is [string]) { if ($y.Length -ge 4096) { $out["$($v.Name).$k chars"] = $y.Length } }
          elseif ($y -is [Collections.ICollection]) { $out["$($v.Name).$k"] = $y.Count }
        }
      }
    }
  }
  $out
}

function Write-MemReport([long]$now) {
  if ($now -lt $MemRep.at) { return }
  $MemRep.at = $now + 600000
  try {
    # A full collection first: the heap otherwise swings by a hundred MB or more between
    # collections, which hides any real growth and keeps memory Unreal could use.
    $gcWatch = [Diagnostics.Stopwatch]::StartNew()
    [GC]::Collect(); [GC]::WaitForPendingFinalizers(); [GC]::Collect()
    $gcMs = $gcWatch.ElapsedMilliseconds
    $p = [Diagnostics.Process]::GetCurrentProcess()
    $mb = { param($b) [Math]::Round($b / 1MB) }
    $rs = -1; try { $rs = @(Get-Runspace).Count } catch {}
    $sizes = Get-CollectionSizes
    if (-not $MemRep.start) { $MemRep.start = $sizes }
    $big = ($sizes.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 6 | ForEach-Object { "$($_.Key) $($_.Value)" }) -join ', '
    $grew = ($sizes.GetEnumerator() | ForEach-Object { [pscustomobject]@{ k = $_.Key; d = $_.Value - [int]$MemRep.start[$_.Key] } } |
        Where-Object { $_.d -gt 0 } | Sort-Object d -Descending | Select-Object -First 5 | ForEach-Object { "$($_.k) +$($_.d)" }) -join ', '
    Write-HwLog ("Memory: working set {0} MB, private {1} MB, .NET heap {2} MB (after a {9} ms collection), runspaces {3}, handles {4}, threads {5}, errors {6}. Biggest: {7}. Grew since start: {8}." -f
      (& $mb $p.WorkingSet64), (& $mb $p.PrivateMemorySize64), (& $mb ([GC]::GetTotalMemory($false))), $rs, $p.HandleCount, $p.Threads.Count,
      $Error.Count, $big, $(if ($grew) { $grew } else { 'nothing' }), $gcMs) -Always
    $MemRep.privateMb = [long](& $mb $p.PrivateMemorySize64)
    # The safety net: once a day between 03:00 and 05:59, after 12 hours up, and only when
    # over 600 MB even after the collection (it starts near 180 MB and settles near 350),
    # start a fresh copy and stop. The finally block saves as on any stop; the new copy
    # waits for this one (-Restarted) and replays to the board as at any start.
    # HOMEWATCH_RESTART_TEST=1 (for testing) skips the time, uptime and size checks.
    $test = $env:HOMEWATCH_RESTART_TEST -eq '1'
    $hour = [DateTime]::Now.Hour
    $day = [DateTime]::Now.ToString('yyyy-MM-dd', $Inv)
    if (-not $DryRun -and $MemRep.restartDay -ne $day -and
        ($test -or ($hour -ge 3 -and $hour -lt 6 -and $now -gt 43200000 -and $MemRep.privateMb -gt 600))) {
      $MemRep.restartDay = $day
      Write-HwLog "Restarting itself to give memory back: $($MemRep.privateMb) MB after $([int]($now / 3600000)) h (the daily safety net)." -Always
      $psExe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
      $env:HOMEWATCH_RESTART_TEST = $null   # the new copy doesn't restart again
      Start-Process $psExe -WindowStyle Hidden -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"", '-Restarted'
      $MemRep.restartNow = $true
    }
    $p.Dispose()
  } catch { Write-HwLog "Memory report: $($_.Exception.Message)" -Key 'memrep' }
}

function Update-ClaudeUsage([long]$now) {
  if ($now -lt $Usage.scanAt) { return }
  $Usage.scanAt = $now + 60000
  if (-not [IO.Directory]::Exists($ProjectsDir)) { return }
  $today = [DateTime]::Now.Date
  $day = $today.ToString('yyyy-MM-dd', $Inv)
  if ($Usage.day -ne $day) { $Usage.day = $day; $Usage.msgs = @{}; $Usage.offsets = @{} }   # a new day: count from scratch
  # At most ~300 ms per tick: the first pass of a day can be gigabytes of transcripts,
  # and a long stall here makes the board count the link as lost (4 s). An unfinished
  # pass carries on next tick from the saved offsets.
  $budget = [Diagnostics.Stopwatch]::StartNew()
  $unfinished = $false
  try {
    foreach ($fi in (New-Object IO.DirectoryInfo $ProjectsDir).EnumerateFiles('*.jsonl', [IO.SearchOption]::AllDirectories)) {
      if ($budget.ElapsedMilliseconds -gt 300) { $unfinished = $true; break }
      if ($fi.LastWriteTime -lt $today) { continue }
      $off = [long]$Usage.offsets[$fi.FullName]
      if ($fi.Length -lt $off) { $off = 0L }
      if ($fi.Length -eq $off) { continue }
      $fs = New-Object IO.FileStream($fi.FullName, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
      try {
        $null = $fs.Seek(-1, [IO.SeekOrigin]::End)
        $endsWithNl = $fs.ReadByte() -eq 10   # if not, the last line is still being written: leave it for next time
        $null = $fs.Seek($off, [IO.SeekOrigin]::Begin)
        $rd = New-Object IO.StreamReader($fs, $Utf8)
        $pos = $off
        while ($null -ne ($line = $rd.ReadLine())) {
          if ($rd.EndOfStream -and -not $endsWithNl) { break }
          if ($budget.ElapsedMilliseconds -gt 300) { $unfinished = $true; break }   # this line is read again next time
          $pos += $Utf8.GetByteCount($line) + 1
          $u = $line.LastIndexOf('"usage":{')
          if ($u -lt 0) { continue }
          if ($line -notmatch '"id":"(msg_[A-Za-z0-9]+)"') { continue }
          $id = $Matches[1]
          $ts = [regex]::Match($line, '"timestamp":"([^"]+)"')
          if ($ts.Success) { try { if ([DateTimeOffset]::Parse($ts.Groups[1].Value).LocalDateTime -lt $today) { continue } } catch {} }
          $sid = [regex]::Match($line, '"sessionId":"([0-9a-f]{6})').Groups[1].Value
          $seg = $line.Substring($u, [Math]::Min(600, $line.Length - $u))
          $num = { param($k) $m = [regex]::Match($seg, "`"$k`":(\d+)"); if ($m.Success) { [long]$m.Groups[1].Value } else { 0L } }
          $Usage.msgs[$id] = @{ sid = $sid; in = (& $num 'input_tokens') + (& $num 'cache_read_input_tokens') + (& $num 'cache_creation_input_tokens'); out = (& $num 'output_tokens') }
        }
        $Usage.offsets[$fi.FullName] = $pos
      } finally { $fs.Dispose() }
      if ($unfinished) { break }
    }
  } catch { Write-HwLog "Counting Claude usage: $($_.Exception.Message)" -Key 'usage' }
  if ($unfinished) { $Usage.scanAt = $now + 250; return }   # carry on next tick; send once the pass is done
  if ($S.port -or $DryRun) { Send-UsageLines }
}

function Send-UsageLines {
  $per = @{}; $tin = 0L; $tout = 0L
  foreach ($m in $Usage.msgs.Values) {
    $tin += $m.in; $tout += $m.out
    if (-not $m.sid) { continue }
    if (-not $per[$m.sid]) { $per[$m.sid] = @{ in = 0L; out = 0L } }
    $per[$m.sid].in += $m.in; $per[$m.sid].out += $m.out
  }
  Send-HwLine ('@cuse ' + (ConvertTo-HwJson ([ordered]@{ sid = '*'; in = $tin; out = $tout; n = $Usage.msgs.Count })))
  # The sessions the board may be showing: active in the last hour.
  $recent = (Get-UnixMs) - $ReplayMaxAgeMs
  foreach ($sid in @($per.Keys)) {
    $s = $Sessions[$sid]
    if (-not $s -or $s.last -lt $recent) { continue }
    Send-HwLine ('@cuse ' + (ConvertTo-HwJson ([ordered]@{ sid = $sid; in = $per[$sid].in; out = $per[$sid].out })))
  }
}

# ------------------------------------------------------------------ connections watch
# Which programs on this PC talk to which internet sites, and what's new.
# Every 30 s, in the background: Windows' table of open connections
# (Get-NetTCPConnection) with the program behind each, named by the DNS cache
# when Windows looked the name up, else by the address's own reverse-DNS name
# (amazonaws.com, 1e100.net = Google...). Reading only; nothing is blocked.
# The first 10 minutes learn what's normal. After that, a program going online
# for the first time is a warning (also in the Security log); a known program
# reaching a new site is a note. Web browsers visit everything: totals only.
$ConnsPath = Join-Path $DataDir 'connections.json'
$Conns = $null
$Browsers = 'chrome', 'msedge', 'firefox', 'brave', 'opera', 'iexplore', 'vivaldi', 'arc', 'librewolf', 'waterfox', 'zen'
$ConnsScript = {
  param([string[]]$KnownIps)
  $ErrorActionPreference = 'SilentlyContinue'
  $names = @{}
  foreach ($c in Get-DnsClientCache) { if ($c.Data -and [int]$c.Type -in 1, 28) { $names[[string]$c.Data] = [string]$c.Entry } }
  $procs = @{}; foreach ($p in Get-Process) { $procs[$p.Id] = $p.ProcessName }
  $rows = @(Get-NetTCPConnection -State Established | Where-Object {
      [string]$_.RemoteAddress -notmatch '^(127\.|10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.|169\.254\.|100\.(6[4-9]|[7-9]\d|1[01]\d|12[0-7])\.|::1$|::ffff:|fe80:|f[cd])' } |
      ForEach-Object { , @([string]$procs[[int]$_.OwningProcess], [string]$_.RemoteAddress, [string]$names[[string]$_.RemoteAddress]) })
  # Reverse-DNS names for addresses not looked up before (a few per round).
  $known = @{}; foreach ($k in $KnownIps) { $known[$k] = 1 }
  $ptr = @{}
  foreach ($ip in @($rows | ForEach-Object { $_[1] } | Select-Object -Unique)) {
    if ($known[$ip] -or $names[$ip] -or $ptr.Count -ge 25) { continue }
    $r = Resolve-DnsName -Name $ip -Type PTR -QuickTimeout -DnsOnly -ErrorAction SilentlyContinue | Where-Object { $_.NameHost } | Select-Object -First 1
    $ptr[$ip] = if ($r) { [string]$r.NameHost } else { '' }
  }
  @{ rows = $rows; ptr = $ptr }
}

function Read-Conns {
  $h = $null
  try { if ([IO.File]::Exists($ConnsPath)) { $h = ConvertTo-Hashtable (ConvertFrom-Json ([IO.File]::ReadAllText($ConnsPath, $Utf8))) } } catch {}
  if (-not ($h -is [hashtable])) { $h = @{} }
  foreach ($k in 'procs', 'pairs', 'ptr') { if (-not ($h[$k] -is [hashtable])) { $h[$k] = @{} } }
  if (-not $h.recent) { $h.recent = @() }
  $script:Conns = $h
}

function Save-Conns {
  try { [IO.File]::WriteAllText($ConnsPath, (ConvertTo-Json $Conns -Depth 5 -Compress), $Utf8) } catch {}
}

function Get-SiteName([string]$Name, [string]$Ip) {
  # "lhr25s34-in-f14.1e100.net" -> "1e100.net"; "a.b.co.uk" -> "b.co.uk"; no name -> the address's first half.
  $Name = $Name.TrimEnd('.').ToLower()
  if ($Name) {
    $p = $Name.Split('.')
    if ($p.Count -ge 3 -and $p[-1].Length -eq 2 -and $p[-2] -in 'co', 'com', 'net', 'org', 'gov', 'edu', 'ac', 'ne', 'or') { return ($p[-3..-1] -join '.') }
    if ($p.Count -ge 2) { return ($p[-2..-1] -join '.') }
    return $Name
  }
  if ($Ip -match '^(\d+\.\d+)\.') { return "$($Matches[1]).x.x" }
  ($Ip.Split(':') | Select-Object -First 2) -join ':'
}

function Get-IncomingFindings($ports) {
  # Programs that accept connections from the network (the network check's
  # listening ports, every 30 s): the advice first, then which ones, as many
  # as fit in one finding (the board shows 200 characters).
  $p = @($ports | Where-Object { $_ })
  if ($null -eq $ports) { return , @() }
  if (-not $p.Count) { return , @(, @(1, 'Incoming: no programs accept connections from the network.')) }
  $risky = @($p | Where-Object { [int]$_[0] -in 3389, 22, 23, 21, 5900, 5800 }).Count -gt 0
  $out = New-Object Collections.Generic.List[object]
  $s1 = if ($p.Count -ne 1) { 's' } else { '' }
  if ($risky) { $out.Add(@(2, "Incoming: $($p.Count) port$s1 open to the network. Remote access (RDP/SSH/VNC/FTP/Telnet) is reachable: turn it off if you don't use it.")) }
  else { $out.Add(@(4, "Incoming: $($p.Count) port$s1 open to the network, normal Windows services; the firewall decides who may connect.")) }
  $list = 'Ports: '
  for ($i = 0; $i -lt $p.Count; $i++) {
    $item = "$([int]$p[$i][0]) $(Limit-Text ([string]$p[$i][1]) 16)"
    $more = $p.Count - $i - 1
    if (($list + $item + $(if ($more) { ", +$more more." } else { '.' })).Length -gt 200 -and $i) { $list = $list.TrimEnd(', ') + ", +$($p.Count - $i) more."; break }
    $list += $item + $(if ($more) { ', ' } else { '.' })
  }
  $out.Add(@(4, $list))
  , $out.ToArray()
}

function Update-Conns($res) {
  if ($null -eq $Conns) { Read-Conns }
  $now = Get-UnixMs
  if (-not $Conns.since) { $Conns.since = $now }
  $learning = $now - [long]$Conns.since -lt 600000
  foreach ($kv in $res.ptr.GetEnumerator()) { $Conns.ptr[$kv.Key] = $kv.Value }
  if ($Conns.ptr.Count -gt 3000) { $Conns.ptr = @{} }   # start the name cache over now and then
  $live = @{}; $count = 0
  $recent = New-Object Collections.Generic.List[object]
  foreach ($x in @($Conns.recent)) { if ($x -and $now - [long]$x.at -lt 86400000) { $recent.Add($x) } }
  foreach ($row in @($res.rows)) {
    $proc = if ($row[0]) { [string]$row[0] } else { 'unknown' }
    $name = if ($row[2]) { [string]$row[2] } else { [string]$Conns.ptr[[string]$row[1]] }
    $site = Get-SiteName $name ([string]$row[1])
    $count++
    if (-not $live[$proc]) { $live[$proc] = @{} }
    $live[$proc][$site] = 1
    $newProc = -not $Conns.procs.ContainsKey($proc)
    if ($newProc) {
      $Conns.procs[$proc] = $now
      if (-not $learning) {
        $recent.Add(@{ at = $now; m = 2; t = "$(Limit-Text $proc 24) went online for the first time: $site" })
        Add-SecEvent 2 'pc' "New program online: $(Limit-Text $proc 24) connected to $site"
      }
    }
    if ($Browsers -contains $proc.ToLower()) { continue }
    $pair = "$proc|$site"
    if (-not $Conns.pairs.ContainsKey($pair)) {
      $Conns.pairs[$pair] = $now
      if (-not $learning -and -not $newProc) { $recent.Add(@{ at = $now; m = 4; t = "$(Limit-Text $proc 24) -> $site (new site)" }) }
    }
  }
  if ($Conns.pairs.Count -gt 5000) {   # forget the oldest
    foreach ($k in @($Conns.pairs.GetEnumerator() | Sort-Object { [long]$_.Value } | Select-Object -First 1000 | ForEach-Object { $_.Key })) { $Conns.pairs.Remove($k) }
  }
  while ($recent.Count -gt 40) { $recent.RemoveAt(0) }
  $Conns.recent = $recent.ToArray()
  Save-Conns
  # The findings for the board's Connections page.
  $f = New-Object Collections.Generic.List[object]
  $top = @($live.GetEnumerator() | Sort-Object { $_.Value.Count } -Descending | Select-Object -First 6 | ForEach-Object { "$(Limit-Text $_.Key 14) $($_.Value.Count)" })
  $f.Add(@(4, "Now: $count connection$(if ($count -ne 1) { 's' }) to the internet from $($live.Count) program$(if ($live.Count -ne 1) { 's' }). Sites each: $($top -join ', ')"))
  foreach ($x in (Get-IncomingFindings $S.listenPorts)) { $f.Add($x) }
  if ($learning) { $f.Add(@(4, "Learning what's normal until $(Format-LocalTime ([long]$Conns.since + 600000) 'HH:mm'); after that new programs and sites show here.")) }
  $shown = 0
  foreach ($x in @($recent.ToArray() | Sort-Object { [long]$_.at } -Descending)) {
    if ($shown -ge 14) { break }
    $f.Add(@([int]$x.m, "$(Format-LocalTime ([long]$x.at) 'HH:mm') $($x.t)")); $shown++
  }
  if (-not $learning -and -not @($recent | Where-Object { $_.m -eq 2 }).Count) { $f.Add(@(1, 'No new programs online in the last 24 hours.')) }
  $f.Add(@(4, 'Browsers visit everything, so only their totals count. Names: the DNS cache, else the address''s own name (amazonaws.com, 1e100.net = Google).'))
  $S.conns = $f
  $h = Get-ShortHash ((@($f | ForEach-Object { "$($_[0])$($_[1])" }) -join "`n"))
  if (($S.port -or $DryRun) -and ($h -ne $S.connsHash -or (Get-Ms) - [long]$S.connsAt -gt 300000)) {
    $S.connsHash = $h; $S.connsAt = Get-Ms
    Send-Findings 'conns' $f 0 -Quiet
  }
}

function Update-ConnsJobs([long]$now) {
  $res = Receive-Bg 'conns' 90000
  if ($null -ne $res) {
    $r = $res | Where-Object { $_ -is [hashtable] } | Select-Object -First 1
    if ($r) { Update-Conns $r }
  }
  if (-not $Bg.conns -and $now -ge $Due.conns) {
    $Due.conns = $now + 30000
    if ($null -eq $Conns) { Read-Conns }
    $null = Start-Bg 'conns' $ConnsScript @(, [string[]]@($Conns.ptr.Keys))
  }
}

# ------------------------------------------------------------------ backups of the board itself
# The board sends its own saved state ("@bak..." lines: settings, Sprig, My
# network's trusted access points, game records, and its Security log), and it's
# kept here per board in board-backup.json. A new or wiped board ("fresh":
# Sprig just planted, nothing logged) is offered the richest backup (@bakinfo);
# if you accept on the board ("@req restore"), it's sent back (@restore...),
# the board saves it and restarts as it was. Until you decide, a fresh board's
# backups don't replace anything.
$BackupPath = Join-Path $DataDir 'board-backup.json'
$Backup = $null
$BakState = @{ board = ''; offering = ''; dirty = $false; savedAt = 0L }

function Read-Backup {
  $h = $null
  try { if ([IO.File]::Exists($BackupPath)) { $h = ConvertTo-Hashtable (ConvertFrom-Json ([IO.File]::ReadAllText($BackupPath, $Utf8))) } } catch {}
  if (-not ($h -is [hashtable])) { $h = @{} }
  foreach ($k in 'boards', 'skipped') { if (-not ($h[$k] -is [hashtable])) { $h[$k] = @{} } }
  $script:Backup = $h
}

function Save-Backup {
  try { [IO.File]::WriteAllText($BackupPath, (ConvertTo-Json $Backup -Depth 6 -Compress), $Utf8) } catch { Write-HwLog "Writing board-backup.json: $($_.Exception.Message)" -Key 'bak-w' }
  $BakState.dirty = $false; $BakState.savedAt = Get-Ms
}

function Receive-Backup([string]$Line) {
  if ($null -eq $Backup) { Read-Backup }
  $sp = $Line.IndexOf(' ')
  if ($sp -lt 0) { return }
  $kind = $Line.Substring(0, $sp); $j = $null
  try { $j = ConvertFrom-Json $Line.Substring($sp + 1) } catch { return }
  if (-not $j) { return }
  switch ($kind) {
    '@bakhello' {
      $id = Limit-Text $j.board 17
      $BakState.board = $id; $BakState.offering = ''
      $b = $Backup.boards[$id]
      $info = [ordered]@{ logSeq = $(if ($b) { [long]$b.logSeq } else { 0L }) }
      # A fresh board: offer the richest backup (its own, if it was wiped, or another board's).
      if ([int]$j.fresh -eq 1 -and -not $Backup.skipped[$id]) {
        $best = $null
        foreach ($kv in $Backup.boards.GetEnumerator()) {
          $o = $kv.Value
          if ([long]$o.pet -lt 3600 -or [long]$o.pet -le [long]$j.pet + 1800) { continue }
          if (-not $best -or [long]$o.pet -gt [long]$best.Value.pet) { $best = $kv }
        }
        if ($best) {
          $BakState.offering = $best.Key
          $info.offer = [ordered]@{ from = $best.Key; when = [long]$best.Value.when; pet = [long]$best.Value.pet; log = @($best.Value.log).Count }
          Write-HwLog "Board $id looks new or wiped: offering the backup of board $($best.Key) from $(Format-LocalTime ([long]$best.Value.when) 'yyyy-MM-dd HH:mm')." -Always
        }
      }
      Send-HwLine ('@bakinfo ' + (ConvertTo-HwJson $info))
    }
    '@bak' {
      $id = Limit-Text $j.board 17
      if (-not $id -or $BakState.offering) { return }   # undecided fresh board: keep what's there
      $b = $Backup.boards[$id]
      if (-not $b) { $b = @{ blobs = @{}; log = @(); logSeq = 0L; pet = 0L }; $Backup.boards[$id] = $b }
      if (-not ($b.blobs -is [hashtable])) { $b.blobs = @{} }
      $b.blobs["$($j.ns)/$($j.k)"] = [string]$j.v
      if ($null -ne $j.pet) { $b.pet = [long]$j.pet }
      $b.when = Get-UnixMs
      $BakState.dirty = $true
    }
    '@baklog' {
      $id = Limit-Text $j.board 17
      if (-not $id -or $BakState.offering) { return }
      $b = $Backup.boards[$id]
      if (-not $b) { $b = @{ blobs = @{}; log = @(); logSeq = 0L; pet = 0L }; $Backup.boards[$id] = $b }
      if ([long]$j.seq -le [long]$b.logSeq) { return }
      $list = New-Object Collections.Generic.List[object]
      foreach ($x in @($b.log)) { if ($x) { $list.Add($x) } }
      $list.Add(@{ seq = [long]$j.seq; u = [long]$j.u; m = [int]$j.m; s = [string]$j.s; x = [string]$j.x })
      while ($list.Count -gt 300) { $list.RemoveAt(0) }
      $b.log = $list.ToArray(); $b.logSeq = [long]$j.seq; $b.when = Get-UnixMs
      $BakState.dirty = $true
    }
  }
  if ($BakState.dirty -and (Get-Ms) - $BakState.savedAt -gt 5000) { Save-Backup }
}

function Send-Restore {
  if ($null -eq $Backup) { Read-Backup }
  $from = $BakState.offering
  $b = if ($from) { $Backup.boards[$from] } else { $null }
  if (-not $b) { Send-ToolStatus 'restore' 'error' 'No backup to restore'; return }
  foreach ($kv in @($b.blobs.GetEnumerator())) {
    $p = $kv.Key.Split('/'); $hex = [string]$kv.Value
    for ($o = 0; $o -lt $hex.Length; $o += 300) {
      Send-HwLine ('@restore ' + (ConvertTo-HwJson ([ordered]@{ ns = $p[0]; k = $p[1]; off = $o; len = $hex.Length; v = $hex.Substring($o, [Math]::Min(300, $hex.Length - $o)) })))
    }
  }
  foreach ($x in @($b.log)) {
    if (-not $x) { continue }
    Send-HwLine ('@restorelog ' + (ConvertTo-HwJson ([ordered]@{ u = [long]$x.u; m = [int]$x.m; s = (Limit-Text $x.s 10); x = (Limit-Text $x.x 150) })))
  }
  Send-HwLine '@restoredone {}'
  Write-HwLog "Restored the backup of board $from onto board $($BakState.board)." -Always
  $BakState.offering = ''
}

# ------------------------------------------------------------------ main
$mutex = $null; $owned = $false
$mutexName = 'Local\HomeWatchCompanion'
if ($DryRun) { $mutexName = 'Local\HomeWatchCompanion-DryRun' }   # a dry run may run beside the real one
try {
  $mutex = New-Object Threading.Mutex($false, $mutexName)
  # After a self-restart the old copy may still be saving and closing: wait for it (20 s at most).
  try { $owned = $mutex.WaitOne($(if ($Restarted) { 20000 } else { 0 })) } catch [Threading.AbandonedMutexException] { $owned = $true }
} catch { $owned = $true; Write-HwLog "Single-instance check failed: $($_.Exception.Message)" -Always }
if (-not $owned) {
  Write-HwLog 'Another companion is already running; this one exits.'
  exit 0
}

if ([IO.File]::Exists($StopPath)) {
  $age = ([DateTime]::UtcNow - [IO.File]::GetLastWriteTimeUtc($StopPath)).TotalSeconds
  try { [IO.File]::Delete($StopPath) } catch {}
  if ($age -lt 15) {
    Write-HwLog 'A stop-request was waiting at start-up; exiting.' -Always
    try { $mutex.ReleaseMutex(); $mutex.Dispose() } catch {}
    exit 0
  }
  Write-HwLog 'Removed an old stop-request left from earlier.' -Always
}

$exitReason = 'interrupted'
Write-HwLog "Started (pid $PID$(if ($DryRun) { ', dry run' })$(if ($Seconds -gt 0) { ", $Seconds s" }))." -Always
try {
  Initialize-Stats
  Start-DeviceEvents
  Read-NewEvents -Initial
  Update-Titles; $Due.titles = (Get-Ms) + 5000
  Write-HwLog "Ready after $(Get-Ms) ms." -Always
  if ($DryRun) { Send-Hello }
  $endAt = [long]::MaxValue
  if ($Seconds -gt 0) { $endAt = (Get-Ms) + [long]$Seconds * 1000 }
  $evInfo = New-Object IO.FileInfo $EventsPath
  # Four ticks a second. A tick with nothing to do only checks two files: in
  # PowerShell even idle function calls add up, so the work is gated here.
  while ($true) {
    $now = $Clock.ElapsedMilliseconds
    if ($now -ge $endAt) { $exitReason = "-Seconds $Seconds reached"; break }
    if ([IO.File]::Exists($StopPath)) {
      try { [IO.File]::Delete($StopPath) } catch {}
      $exitReason = 'stop-request'; break
    }
    if ($MemRep.restartNow) {  # the daily self-restart (Write-MemReport): the finally block saves, the new copy waits
      $exitReason = 'daily self-restart to give memory back'; break
    }
    try {
      if (-not $DryRun) {
        if ($S.port) {
          $waiting = 0
          try { $waiting = $S.port.BytesToRead } catch { Close-Board "read failed: $($_.Exception.Message)" }
          if ($waiting -gt 0) { Read-Board }
          if ($S.link -eq 'pc' -and $S.port -and $S.port.IsClosed -and $S.port.BytesToRead -eq 0) { Close-Board 'the PC version closed the link' }
          # A board plugged in takes over from the PC version (the cheap port check; WMI only on changes).
          if ($S.link -eq 'pc' -and $S.port -and $now -ge $Due.search) {
            $Due.search = $now + $(if ($now -lt $S.huntUntil) { 500 } else { 3000 })
            $found = Find-BoardPort
            if ($found -and $found -ne $S.busyPort) {
              Close-Board 'a board was plugged in: it takes over'
              Connect-Board
            }
          }
        } elseif ($now -ge $Due.search) {
          $Due.search = $now + $(if ($now -lt $S.huntUntil -or $S.boardPort) { 500 } else { 3000 })
          Connect-Board
          # Not while a board just found is being primed: it gets the link next.
          $boardJustFound = $S.boardPort -and ((Get-Ms) - $S.boardSince) -lt 10000
          if (-not $S.port -and -not $boardJustFound) { Connect-PcVersion }
        }
        # With the board connected, no pipe waits: a PC version would connect to a pipe nobody serves.
        if ($S.port -and $S.link -ne 'pc' -and $S.pcPipe) { try { $S.pcPipe.Dispose() } catch {}; $S.pcPipe = $null }
      }
      $evInfo.Refresh()
      if ($evInfo.Exists) { if ($evInfo.Length -ne $S.evOffset) { Read-NewEvents } } else { $S.evOffset = 0L }
      # These run with or without a board: a PC without one still shares its
      # Claude sessions with the PC that has it.
      if ($now -ge $Due.titles) { $Due.titles = $now + 5000; Update-Titles }
      Update-NetChecks $now
      Update-Inet
      Update-PcWatchJobs $now
      Update-Health $now
      Update-ConnsJobs $now
      if ($now -ge $Due.data) { $Due.data = $now + 10000; Update-DataUse $now }   # counts with or without the board
      Write-MemReport $now                          # every 10 minutes: memory and table sizes, in companion.log
      if ($BakState.dirty -and $now - $BakState.savedAt -gt 5000) { Save-Backup }
      Update-Listen
      Update-Peers $now
      if ($DryRun -or $S.port) {            # nothing to measure for while the board is away
        if ($now -ge $Due.time) { Send-TimeLine }   # every 10 minutes: keeps the board's clock from drifting
        Update-ClaudeUsage $now                      # once a minute
        if ($S.nvPath) { Update-NvSmi }
        if ($now -ge $Due.sys) {
          $Due.sys += 1000
          if ($Due.sys -le $now) { $Due.sys = $now + 1000 }
          if ($now -ge $Due.nets) { $Due.nets = $now + 10000; Update-NetList }
          if ($now -ge $Due.top)  { $Due.top = $now + 3000; Update-Top }
          if ($now -ge $Due.gpu)  { $Due.gpu = $now + 2000; if (-not (Test-NvFresh)) { Update-Gpu } }
          if ($now -ge $Due.bat)  { $Due.bat = $now + 30000; Update-Battery }
          if ($now -ge $Due.therm) {
            $Due.therm = $now + 5000; Update-Thermal
            $S.locked = [bool](Get-Process -Name LogonUI -ErrorAction Ignore)   # runs while the lock screen shows
          }
          Send-HwLine (Get-SysLine)
          if ($S.procsDue) { $S.procsDue = $false; Send-ProcLines }
        }
      }
    } catch { Write-HwLog "Main loop: $($_.Exception.Message)" -Key 'loop' }
    [Threading.Thread]::Sleep(250)
  }
} finally {
  Close-Board 'companion stopping'
  if ($S.pcPipe) { try { $S.pcPipe.Dispose() } catch {} }
  Stop-NvSmi
  if ($BgPool) { try { $BgPool.Close(); $BgPool.Dispose() } catch {} }
  $InetCfg.stop = $true
  if ($S.devEvents) { try { Unregister-Event -SourceIdentifier 'hwDevChange' } catch {} }
  if ($BakState.dirty) { Save-Backup }
  if ($DataCtr.dirty) { Save-DataUse }
  Write-HwLog "Stopped ($exitReason)." -Always
  if ($mutex) {
    try { $mutex.ReleaseMutex() } catch {}
    try { $mutex.Dispose() } catch {}
  }
}
exit 0
