# HomeWatch: notes for Claude

Firmware for a LilyGO T-Display-S3 (ESP32-S3) plus a PowerShell companion on
the PC. `README.md` documents every page, button and the companion: read it
before changing anything. `SETUP.md` is the checklist for a new PC.

## Rules for the project
- Scanning is passive by default. Anything that sends traffic to devices
  belongs in "Active scans" and only runs on a network confirmed as theirs
  (the companion enforces it). Checks that only talk to public sites belong
  in "Security". Checks that send the public IP out (Internet exposure, VPN
  check) are run by the owner.
- Lists wrap at the top while holding. Button timing stays at 700 ms long
  press, 300 ms repeat, 250 ms hold grace (`input.cpp`) unless they say so.
- Never split a sentence across screens: report lists page at whole findings
  (`report.h`). Companion findings stay within 200 characters.
- Night mode must stay switchable off. Declined: a guest-WiFi QR code, a
  camera & mic light, a lock-PC button.
- New main pages go at the END of `MAIN_PAGES` (settings store them by
  position).
- Tools that do the same job get merged; similar tools with different jobs
  stay apart. Ask before merging.


## The PC version (pc\, private)
`pc\build.ps1` builds the firmware for Windows (`pc\README.md`); it's also a
fast compile check before flashing. Firmware changes for it stay behind
`#ifdef HOMEWATCH_PC` (or `SNIFF_POSSIBLE`) so the board is unchanged. It
scans WiFi for real (2.4/5/6 GHz); pages that need raw WiFi listening must say
"needs the board" there, never show an all-clear. Ordinary scans are fine
anywhere; tools that act on a network stay in "Active scans" (owner,
2026-12-05). `pc\` is in publish.ps1's private paths.

## Working on it
- Pinned toolchain: ESP32 Arduino core 2.0.14, TFT_eSPI 2.5.43 with Setup206,
  ArduinoJson 7.4.3, arduino-cli. A full rebuild after a widely included
  header changes takes 10-15 minutes: run it in the background.
- `tools\hw.ps1` compile / flash / monitor / pack. `monitor -SendFile` takes
  "seconds:text" lines; the seconds are absolute, not delays. Serial commands
  only work while hw.ps1 has paused the companion.
- After editing the companion, copy it to `%USERPROFILE%\.homewatch` (or run
  `install-companion.ps1` again); check `companion.log` there afterwards.
- Start the companion only with `companion\start-companion.ps1`, never a
  plain `Start-Process`: your commands run inside the Claude app's Windows
  job, and a companion started in it dies silently when the app closes.
- The Claude desktop app keeps registry and AppData changes made from inside
  it (your commands included) private to itself. Windows' login never saw the
  Startup shortcut, Run entry or `%LOCALAPPDATA%\HomeWatch` installed from
  here (found 2026-12-04). So the companion lives in `%USERPROFILE%\.homewatch`
  (not redirected), and `install-companion.ps1` writes its Run entry ("HomeWatch
  companion") through a WMI-started helper (`Invoke-Outside`). To see what
  Windows sees, check from such a process too. Inside the app the entry can
  read as missing. PC watch skips only that exact entry. Never
  `New-Item -Force` an existing registry key: it empties the key.
- The board counts the PC as gone after 4 s without a line from the
  companion, so every step of its main loop must stay well under a second:
  slice long work across ticks (`Update-ClaudeUsage` has a 300 ms budget) and
  avoid per-process .NET calls (`Update-Top` reads all processes in one
  Windows call; the old way took 6 s on a PC with 400+ processes).
- Windows PowerShell 5.1: names ignore case (a local `$s` hides `$S`),
  `@($null).Count` is 1, `"$var:"` is a parse error (`${var}:`),
  `@($genericList)` throws (use `.ToArray()`), and a native program's stderr
  under `$ErrorActionPreference = 'Stop'` throws when redirected.
- A PC's first open of the board's port after a plug-in resets the ESP32-S3
  (hardware; DTR/RTS settings make no difference, tested 2026-12-04, and the S3
  can't disable it). The companion "primes" a new board with an open/close, the
  firmware hides the reset after power-on and, with a battery, resumes the page
  and timers after it. See README "Known quirks". Don't "fix" it host-side.
- The companion's background checks run in a shared runspace pool (Start-Bg):
  a fresh runspace per check leaked ~40 KB of native memory each in Windows
  PowerShell 5.1. Don't go back to `[powershell]::Create()` per check. Its
  "Memory:" line in companion.log (every 10 min) shows the biggest and fastest-
  growing tables. Use `-ErrorAction Ignore`, not `SilentlyContinue`, for checks
  that fail routinely in the main loop: SilentlyContinue still fills `$Error`.
- WiFi and Bluetooth share one radio: Bluetooth scanning takes about 90% of
  it, so pages that need both take turns (Attack watch).
