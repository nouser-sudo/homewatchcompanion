# Setting up HomeWatch on a new PC

Written for the AI that does the install (Claude Code or similar). The owner
plugs the board in and asks you to set HomeWatch up; you do the steps below,
and leave the owner only what this file marks **owner**. Read `CLAUDE.md`
next to this file before you start: it has the owner's rules.

## What you are setting up

- **The board:** a LilyGO T-Display-S3 (ESP32-S3) with two buttons and a
  screen. It already runs its firmware and keeps its settings, games, Security
  log and this setup pack. **Do not flash or erase it** unless the owner asks
  for a firmware change (`tools\hw.ps1 erase` wipes everything, pack included).
- **The companion:** `companion\homewatch-companion.ps1`, a PowerShell script
  that runs hidden on the PC and feeds the board over USB: the PC dashboard,
  the Claude page, PC security, Connections, Internet health, Data use and
  the board's backups. Installing it is the main job here.
- **The project files:** this folder, unpacked from the board's setup pack.
  The owner's main PC keeps the real git repository; the pack holds the last
  commit plus the history as `HomeWatch-history.bundle`.

## Ground rules (from CLAUDE.md; don't skip)

- **Owner:** secrets. The WiFi password lives in
  `firmware\HomeWatch\homewatch_config.h`, which is never in the pack. Never
  ask for it, type it, or create that file with real values. It is only
  needed to build firmware, not to use the board.
- **Owner:** Windows prompts. Before anything that shows an admin ("allow
  changes?"), firewall or similar prompt, tell the owner in a sentence what it
  does, and let them approve it.
- Don't run the board's **Active scans**, and don't run the Internet exposure
  or VPN checks (they send the public IP out): those are the owner's to start.

## Facts you will need

| | |
|---|---|
| Board's USB ID | `USB\VID_303A&PID_1001` ("USB Serial Device (COMn)") |
| Serial settings | 115200 baud, lines end in `\n`, **DTR and RTS off** (RTS on holds the board in reset) |
| One program per port | while the companion runs it holds the port; stop it first (below) |
| Companion folder | `%USERPROFILE%\.homewatch` (script, `companion.log`, `board.log`, its data) |
| Stop the companion | create the file `%USERPROFILE%\.homewatch\stop-request` (it exits within a second or two) |
| Start the companion | `powershell -NoProfile -ExecutionPolicy Bypass -File companion\start-companion.ps1`; **never a plain `Start-Process`** (see below) |
| Default project folder | `Documents\ESP32\HomeWatch` (any folder works) |
| Shell | Windows PowerShell 5.1; see the gotchas in `CLAUDE.md` |

Why `start-companion.ps1`: you run your commands inside the AI app's Windows
"job", and the app ends everything in that job when it closes or restarts. A
companion started from there with `Start-Process` dies with the app, without a
word in its log, and the board shows no PC until the next login (this
happened on the laptop). `start-companion.ps1` starts it outside the job.
`install-companion.ps1` and `tools\hw.ps1` already use it.

Find the board's port (don't trust `[IO.Ports.SerialPort]::GetPortNames()`
alone: it can list a port whose device is unplugged):

```powershell
Get-CimInstance Win32_PnPEntity | Where-Object { $_.PNPDeviceID -like 'USB\VID_303A&PID_1001*' -and $_.Name -match '\((COM\d+)\)' } | ForEach-Object { $Matches[1] }
```

Nothing printed: the board isn't plugged in, or the cable only charges. Ask
the owner to plug it into another port or use another cable.

## Step 0. Look at what is already there

- `%USERPROFILE%\.homewatch\homewatch-companion.ps1` exists: the companion is
  already installed, so this is an **update**: pull the pack (step 1) and
  run the installer again (step 2). Re-running is safe. If the HomeWatch
  folder has a `.git` folder, don't unpack over it: update it with
  `sync-from-pack.ps1` (step 4, "The git history").
- A companion is running if this prints a process id:
  ```powershell
  Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object { $_.CommandLine -like '*homewatch-companion.ps1*' } | Select-Object -ExpandProperty ProcessId
  ```
  Stop it before using the serial port yourself (the stop-request file).

## Step 1. Copy the pack off the board

You may already have done this: you are reading this file. If not (or to
update), the board explains it itself: send `pack` and it prints the
details; while no companion talks to it, it also prints a hint every 15 s.

Save the board's pull script (replace `COM3` with the port found above):

```powershell
$port = New-Object IO.Ports.SerialPort 'COM3', 115200
$port.DtrEnable = $false; $port.RtsEnable = $false; $port.NewLine = "`n"; $port.ReadTimeout = 500
$port.Open(); $port.WriteLine('pack script')
$lines = New-Object Collections.Generic.List[string]; $on = $false; $until = (Get-Date).AddSeconds(10)
while ((Get-Date) -lt $until) {
  try { $l = $port.ReadLine().TrimEnd("`r") } catch { continue }
  if ($l -like '----- end of pull-pack.ps1*') { break }
  if ($on) { $lines.Add($l) }
  if ($l -like '----- pull-pack.ps1*') { $on = $true }
}
$port.Close()
Set-Content pull-pack.ps1 $lines -Encoding UTF8
```

Then run it (`-Out <folder>` to unpack elsewhere, `-Port COM3` to skip the
search):

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File pull-pack.ps1
```

Expected: about 60 lines saved; the pull takes 5-10 s (e.g. "483 of 483 pieces"),
checks the sha256 and unpacks into `Documents\ESP32`: a `HomeWatch` folder. `homewatch_config.h` is never
in it. Unpacking over an older copy replaces its files; files you added
there stay.

## Step 2. Install the companion

Tell the owner what the installer changes, then run it from the `HomeWatch`
folder (no admin rights needed):

1. copies the companion (and `oui.txt`, the device-maker list) to
   `%USERPROFILE%\.homewatch`, plus, once, the saved data from the old
   `%LOCALAPPDATA%\HomeWatch` folder (left in place);
2. backs up Claude Code's user settings (`%USERPROFILE%\.claude\settings.json`
   to `settings.json.homewatch-backup-<date-time>`) and adds the HomeWatch
   hook for 7 events, leaving every other setting alone. The hook records only
   short labels (event, session id, folder name, tool name), never prompts,
   file contents or output. Since this edits your own settings, Claude Code
   may ask the owner to approve it;
3. adds "HomeWatch companion" to the user's Run list
   (`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`; starts hidden at
   login) and removes the older Startup-folder shortcut. It writes these from
   a helper process started through WMI: the Claude desktop app keeps registry
   and AppData changes made from inside it private, so Windows' login never
   saw them when they were written directly. Inside the Claude app the entry
   can look missing; check from outside (for example `reg query` run through
   `Invoke-CimMethod Win32_Process Create`);
4. starts the companion.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File companion\install-companion.ps1
```

`companion\uninstall-companion.ps1` undoes all of it.

## Step 3. Check that it works (don't skip)

Wait 15 s, then read the end of the log:

```powershell
Get-Content "$env:USERPROFILE\.homewatch\companion.log" -Tail 8
```

Good: "Started", "Ready after N ms" and **"Connected to the board on
COMn."**, with no "Disconnected" lines after it. Ask the owner to glance at
the board: the PC page shows this PC's CPU, memory and network moving.

Then watch it for a minute. The board counts the PC as gone after **4 s**
without a line from the companion, so a companion that stalls makes the
board's pages flip to "No data from the PC" and the board print its pack hint
again. The board's
lines land in `board.log`:

```powershell
Select-String -Path "$env:USERPROFILE\.homewatch\board.log" -Pattern 'carries the HomeWatch setup pack' | Select-Object -Last 3
```

Hints with today's time from after the "Connected" line mean the companion is
stalling. Measure it: stop the companion (stop-request file), run a dry run
(it talks to nobody, just prints what it would send), then start it again:

```powershell
@(powershell -NoProfile -ExecutionPolicy Bypass -File "$env:USERPROFILE\.homewatch\homewatch-companion.ps1" -DryRun -Seconds 30 | Where-Object { $_ -like '@sys *' }).Count
powershell -NoProfile -ExecutionPolicy Bypass -File companion\start-companion.ps1
```

Healthy: about 30 (one `@sys` line a second). Far fewer means one step of
the main loop takes seconds on this PC: time the steps in a copy of the
script to find it. (This happened on the second PC: with 417 processes the
per-process CPU reading took 6 s and the first Claude usage scan of the day
14 s; both are fixed since commit 999cc35. `companion.log` saying "Fast
process list unavailable" means the slow way is back in use.)

**The board doesn't connect when plugged in, and no companion is running**
(the process check in step 0 prints nothing): if the log's last lines carry
no "Stopped (...)", it was killed from outside, usually by an app closing that
it had been started from. Start it with `start-companion.ps1`. When the
companion is running, it finds a plugged-in board by itself within a few
seconds.

## Step 4. Optional; ask the owner

- **Sharing Claude sessions between PCs, and the new-device watch:**
  `companion\allow-peers.ps1` adds two Windows Firewall rules (inbound UDP
  47811 from private address ranges; mDNS 5353 and SSDP 1900 from the local
  subnet on Private networks). **Owner:** Windows shows an admin prompt.
  `-Remove` takes them away again.
- **Confirming the home network:** this PC's companion starts with no
  confirmed networks, so active scans won't run here yet. **Owner**, at home
  on the board: Active scans > LAN devices, hold ▼, then hold ▼ again.
- **The git history:** the owner keeps this PC on the same version through
  git, with the board as the courier (2026-12-06). Pull the pack into a
  temporary folder, then let `toolssync-from-pack.ps1` bring the
  HomeWatch folder up to the pack's commit:
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File pull-pack.ps1 -Out $env:TEMPhwpack
  powershell -NoProfile -ExecutionPolicy Bypass -File $env:TEMPhwpackHomeWatch	oolssync-from-pack.ps1 -Repo <the HomeWatch folder>
  ```
  The first run makes the folder a git repository (every branch) without
  overwriting anything; files that differ show in `git status`. Later runs
  move it forward and stop, changing nothing, if this PC's own commits or
  edits are in the way. It says when the companion changed (run the
  installer again). The same commit as `git log -1 --oneline` on the main
  PC means the same version. Nothing updates by itself: the board carries
  whatever the main PC last flashed or packed (`toolshw.ps1 pack`).

## Step 5. Tell the owner, in a few lines

What works (the board shows this PC), what you left for them (step 4), and
anything that failed, with the log line.

## If you change anything on this PC

This PC isn't where the main repository lives. To bring a change back:

- commit in the HomeWatch folder (made a repository in step 4), then
  `git format-patch -1` (or `git diff > fix.patch` against the unpacked
  files), and
- write a short notes file: what was wrong, how you found it, what changed,
  how you tested it, what isn't tested.

Give both files to the owner; the AI on the main PC applies them, commits,
and refreshes the board's pack. Edit the installed companion only through the
project copy plus `install-companion.ps1` (or copying it over), so the two
stay the same.

## Building the firmware (only when the owner asks for a firmware change)

Nothing needs building just to use the board.

1. Install arduino-cli (`winget install ArduinoSA.CLI`), then:
   ```powershell
   arduino-cli config init
   arduino-cli config add board_manager.additional_urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
   arduino-cli core update-index
   arduino-cli core install esp32:esp32@2.0.14
   arduino-cli lib install "TFT_eSPI@2.5.43" "ArduinoJson@7.4.3"
   powershell -ExecutionPolicy Bypass -File tools\hw.ps1 setup-tft
   ```
   The versions are pinned on purpose (README, "Building and flashing").
   A full rebuild takes 10-15 minutes: run it in the background.
2. Copy `firmware\HomeWatch\homewatch_config.example.h` to
   `homewatch_config.h`. **Owner:** types the WiFi name and password in.
3. `powershell -ExecutionPolicy Bypass -File tools\hw.ps1 flash`. After a
   flash, hw.ps1 refreshes the board's setup pack whenever the commit
   changed (it needs a git repository); `tools\hw.ps1 pack` does it by hand.
