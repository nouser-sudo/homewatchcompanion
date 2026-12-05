<#
.SYNOPSIS
  Build, flash and watch the HomeWatch firmware on a LilyGO T-Display-S3.

.EXAMPLE
  .\tools\hw.ps1 flash                  # compile, upload, then show 20 s of serial output
  .\tools\hw.ps1 monitor -Seconds 60    # just watch the serial output for a minute
  .\tools\hw.ps1 monitor -Send "3:2"    # after 3 s, send "2" (jump to page 2) over serial
  .\tools\hw.ps1 setup-tft              # point TFT_eSPI at LilyGO's Setup206 (redo after a library update)
  .\tools\hw.ps1 erase                  # wipe the board's whole flash, WiFi password included
  .\tools\hw.ps1 pack                   # put a copy of the project on the board (also after a flash, when the commit changed)
#>
param(
  [Parameter(Position = 0)]
  [ValidateSet('setup-tft', 'compile', 'upload', 'monitor', 'flash', 'erase', 'pack')]
  [string]$Action = 'flash',
  [string]$Port = 'COM3',
  [int]$Seconds = 20,
  [string[]]$Define = @(),   # extra -D defines, e.g. -Define NAME=VALUE
  [string[]]$Send = @(),     # "seconds:text" pairs to type into the serial port while monitoring
  [string]$SendFile = '',    # the same, one "seconds:text" per line, read from a file (for text with spaces/JSON)
  [switch]$Reset             # reset the board when the monitor starts (to see boot messages)
)
$ErrorActionPreference = 'Stop'
# "powershell -File" hands arrays over as one comma-joined string; split them back.
# -Send items are separated with | (so they can contain commas, e.g. JSON).
$Define = @($Define | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Send   = @($Send   | ForEach-Object { $_ -split '\|' } | Where-Object { $_ })
if ($SendFile) { $Send += @(Get-Content $SendFile | Where-Object { $_.Trim() }) }

# The HomeWatch companion (companion\) holds the board's serial port while it
# runs. Ask it to step aside before we need the port, and restart it after.
$companionDir = Join-Path $env:USERPROFILE '.homewatch'
function Stop-Companion {
  $procs = @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe' OR Name='pwsh.exe'" -ErrorAction SilentlyContinue |
    Where-Object { $_.CommandLine -like '*homewatch-companion.ps1*' -and $_.CommandLine -notlike '*-DryRun*' })   # dry runs don't hold the port: leave them running
  if (-not $procs) { return $false }
  New-Item -ItemType Directory -Force $companionDir | Out-Null
  Set-Content (Join-Path $companionDir 'stop-request') 'stop'
  for ($i = 0; $i -lt 30 -and (Get-Process -Id $procs[0].ProcessId -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 200 }
  foreach ($p in $procs) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
  Write-Host 'Paused the HomeWatch companion while using the serial port.'
  return $true
}
function Start-Companion {
  # Through start-companion.ps1: started with a plain Start-Process from an app such as Claude,
  # the companion ended (silently) when that app closed or restarted.
  $script = Join-Path $companionDir 'homewatch-companion.ps1'
  if (-not (Test-Path $script)) { return }
  $starter = Join-Path $PSScriptRoot '..\companion\start-companion.ps1'
  if (Test-Path $starter) {
    $said = & $starter -Script $script
    Write-Output ([string]($said | Select-Object -Last 1)).Replace('Started the HomeWatch companion', 'Restarted the HomeWatch companion')
  } else {
    Start-Process powershell.exe -WindowStyle Hidden -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$script`""
    Write-Output 'Restarted the HomeWatch companion.'
  }
}

$cli = (Get-Command arduino-cli -ErrorAction SilentlyContinue).Source
if (-not $cli) { $cli = Join-Path $env:ProgramFiles 'Arduino CLI\arduino-cli.exe' }
$root   = Split-Path -Parent $PSScriptRoot
$sketch = Join-Path $root 'firmware\HomeWatch'
$build  = Join-Path $root 'firmware\build'
$fqbn   = 'esp32:esp32:lilygo_t_display_s3'   # 16MB flash, 3MB app partition, OPI PSRAM, USB serial on boot

function Invoke-SetupTft {
  $file = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Arduino\libraries\TFT_eSPI\User_Setup_Select.h'
  if (-not (Test-Path $file)) { throw "TFT_eSPI not found at $file" }
  $text = [IO.File]::ReadAllText($file)
  $new = $text -replace '(?m)^(\s*)#include <User_Setup\.h>', '$1//#include <User_Setup.h>'
  $new = $new -replace '(?m)^(\s*)//\s*#include <User_Setups/Setup206_LilyGo_T_Display_S3\.h>', '$1#include <User_Setups/Setup206_LilyGo_T_Display_S3.h>'
  if ($new -ne $text) {
    if (-not (Test-Path "$file.orig")) { Copy-Item $file "$file.orig" }
    [IO.File]::WriteAllText($file, $new, (New-Object Text.UTF8Encoding $false))
    Write-Output "Updated $file (original saved as User_Setup_Select.h.orig)"
  } else {
    Write-Output "Already set up: $file"
  }
  Write-Output 'Active setup include(s):'
  Select-String -Path $file -Pattern '^\s*#include <User_Setup' | ForEach-Object { "  line $($_.LineNumber): $($_.Line.Trim())" }
}

function Invoke-Compile {
  $cliArgs = @('compile', '--fqbn', $fqbn, '--build-path', $build, '--warnings', 'default')
  if ($Define.Count -gt 0) {
    $flags = ($Define | ForEach-Object { "-D$_" }) -join ' '
    $cliArgs += @('--build-property', "compiler.cpp.extra_flags=$flags")
    Write-Output "Extra defines: $flags"
  }
  $cliArgs += $sketch
  & $cli @cliArgs
  if ($LASTEXITCODE -ne 0) { throw 'Compile failed.' }
}

# Fallback when the USB link drops out mid-upload (it happened with one cable):
# write each image, and the app in 128 KB pieces, in short separate sessions,
# retrying any piece that fails. Each piece needs only a short flash erase.
function Invoke-ChunkedUpload {
  $esptool = Get-ChildItem (Join-Path $env:LOCALAPPDATA 'Arduino15\packages\esp32\tools\esptool_py') -Recurse -Filter esptool.exe |
    Select-Object -First 1 -ExpandProperty FullName
  $bootApp0 = Join-Path $env:LOCALAPPDATA 'Arduino15\packages\esp32\hardware\esp32\2.0.14\tools\partitions\boot_app0.bin'
  $pieceDir = Join-Path $build 'pieces'
  New-Item -ItemType Directory -Force $pieceDir | Out-Null
  Get-ChildItem $pieceDir -Filter '*.bin' | Remove-Item
  $jobs = @(
    @{ Addr = 0x0; File = Join-Path $build 'HomeWatch.ino.bootloader.bin' },
    @{ Addr = 0x8000; File = Join-Path $build 'HomeWatch.ino.partitions.bin' },
    @{ Addr = 0xE000; File = $bootApp0 })
  $bytes = [IO.File]::ReadAllBytes((Join-Path $build 'HomeWatch.ino.bin'))
  for ($o = 0; $o -lt $bytes.Length; $o += 128KB) {
    $f = Join-Path $pieceDir ('app{0:D2}.bin' -f ($o / 128KB))
    [IO.File]::WriteAllBytes($f, $bytes[$o..([Math]::Min($o + 128KB, $bytes.Length) - 1)])
    $jobs += @{ Addr = 0x10000 + $o; File = $f }
  }
  for ($i = 0; $i -lt $jobs.Count; $i++) {
    $j = $jobs[$i]
    $after = if ($i -eq $jobs.Count - 1) { 'hard_reset' } else { 'no_reset' }
    $ok = $false
    for ($try = 1; $try -le 5 -and -not $ok; $try++) {
      $r = & $esptool --chip esp32s3 --port $Port --baud 921600 --before default_reset --after $after write_flash -z `
        --flash_mode keep --flash_freq keep --flash_size keep ('0x{0:X}' -f $j.Addr) $j.File 2>&1 | Out-String
      $ok = $r -match 'Hash of data verified'
      if (-not $ok) { Start-Sleep -Seconds 2 }
    }
    Write-Output ('  piece {0}/{1} at 0x{2:X}: {3}' -f ($i + 1), $jobs.Count, $j.Addr, $(if ($ok) { 'ok' } else { 'FAILED' }))
    if (-not $ok) { return $false }
  }
  return $true
}

function Invoke-Upload {
  & $cli upload -p $Port --fqbn $fqbn --input-dir $build $sketch
  $ok = $LASTEXITCODE -eq 0
  if (-not $ok) {
    Write-Output 'Upload dropped out. Retrying piece by piece...'
    $ok = Invoke-ChunkedUpload
  }
  if (-not $ok) { throw 'Upload failed. Try another USB cable, or see README.md, "If an upload fails", for the button sequence.' }
}

function Invoke-Monitor {
  $start = Get-Date
  $deadline = $start.AddSeconds($Seconds)
  $pending = @($Send | ForEach-Object {
      $p = $_ -split ':', 2
      [pscustomobject]@{ At = [double]$p[0]; Text = $p[1]; Done = $false }
    })
  $doReset = [bool]$Reset
  $sp = $null
  $buf = ''
  while ((Get-Date) -lt $deadline) {
    $t = ((Get-Date) - $start).TotalSeconds
    if (-not $sp) {
      try {
        $sp = New-Object System.IO.Ports.SerialPort $Port, 115200
        $sp.Encoding = [Text.Encoding]::UTF8
        $sp.DtrEnable = $false
        $sp.RtsEnable = $false
        $sp.WriteTimeout = 1000   # a board that isn't reading would otherwise block Write forever
        $sp.Open()
        if ($doReset) {
          # On the ESP32-S3's built-in USB serial, RTS high with DTR low holds the chip in reset.
          $sp.RtsEnable = $true; Start-Sleep -Milliseconds 100; $sp.RtsEnable = $false
          $doReset = $false
          Write-Output ('{0,6:N1} -- reset board' -f $t)
        }
      } catch {
        $sp = $null; Start-Sleep -Milliseconds 300; continue
      }
    }
    try { $chunk = $sp.ReadExisting() } catch {
      try { $sp.Close() } catch {}
      $sp = $null; continue   # the port disappears for a moment when the board resets
    }
    if ($chunk) {
      $buf += $chunk
      while (($i = $buf.IndexOf("`n")) -ge 0) {
        $line = $buf.Substring(0, $i).TrimEnd("`r")
        $buf = $buf.Substring($i + 1)
        Write-Output ('{0,6:N1} {1}' -f $t, $line)
      }
    }
    foreach ($p in $pending) {
      if (-not $p.Done -and $t -ge $p.At) {
        try { $sp.Write($p.Text + "`n"); Write-Output ("{0,6:N1} >> sent '{1}'" -f $t, $p.Text) } catch {}
        $p.Done = $true
      }
    }
    Start-Sleep -Milliseconds 40
  }
  if ($sp) { try { $sp.Close() } catch {} }
  if ($buf) { Write-Output $buf }
}

# ---- the setup pack: the project, kept on the board for a new PC (firmware pack.h) ----

# Runs a program, ignoring what it prints (Windows PowerShell turns a native
# program's stderr into errors, which 'Stop' would throw on); returns its exit code.
function Invoke-Quiet([scriptblock]$Run) {
  $old = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  try { & $Run 2>&1 | Out-Null } finally { $ErrorActionPreference = $old }
  $LASTEXITCODE
}

# The files of the last commit (never homewatch_config.h: git ignores it), the
# whole git history as a bundle, and any .md documents in the folder above the
# project, as one .tar.gz that unpacks into a HomeWatch folder.
function New-SetupPack {
  $git = (Get-Command git -ErrorAction SilentlyContinue).Source
  if (-not $git -or -not (Test-Path (Join-Path $root '.git'))) { throw 'The setup pack is built from the git repository, and there is none here.' }
  $tar = Join-Path $env:SystemRoot 'System32\tar.exe'
  $stage = Join-Path $env:TEMP 'hw-pack'
  if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
  $proj = Join-Path $stage 'HomeWatch'
  New-Item -ItemType Directory -Force $proj | Out-Null
  $srcTar = Join-Path $stage 'src.tar'
  if (Invoke-Quiet { & $git -C $root archive --format=tar -o $srcTar HEAD }) { throw 'git archive failed' }
  if (Invoke-Quiet { & $tar -xf $srcTar -C $proj }) { throw 'unpacking the archive failed' }
  Remove-Item $srcTar
  if (Invoke-Quiet { & $git -C $root bundle create (Join-Path $proj 'HomeWatch-history.bundle') --all }) { throw 'git bundle failed' }
  $docs = @(Get-ChildItem (Split-Path $root) -Filter *.md | ForEach-Object { Copy-Item $_.FullName $stage; $_.Name })
  $out = Join-Path $env:TEMP 'homewatch-pack.tar.gz'
  if (Test-Path $out) { Remove-Item $out }
  if (Invoke-Quiet { & $tar -czf $out -C $stage (@('HomeWatch') + $docs) }) { throw 'making the .tar.gz failed' }
  Remove-Item -Recurse -Force $stage
  [pscustomobject]@{
    Path = $out
    Commit = (& $git -C $root rev-parse --short HEAD).Trim()
    Date = (& $git -C $root log -1 --format=%cs).Trim()
    Dirty = [bool](& $git -C $root status --porcelain --untracked-files=no)
  }
}

function Open-BoardPort([int]$WaitS = 20) {
  $until = (Get-Date).AddSeconds($WaitS)
  while ($true) {   # after a flash the board restarts: its port comes back after a few seconds
    try {
      $sp = New-Object System.IO.Ports.SerialPort $Port, 115200
      $sp.DtrEnable = $false; $sp.RtsEnable = $false   # RTS high holds the ESP32-S3 in reset
      $sp.NewLine = "`n"; $sp.ReadTimeout = 300; $sp.WriteTimeout = 2000
      $sp.Open()
      return $sp
    } catch {
      if ((Get-Date) -gt $until) { throw "Can't open $Port." }
      Start-Sleep -Milliseconds 500
    }
  }
}

# The first line starting with $Prefix within $Ms (other output is skipped).
function Read-BoardLine($sp, [string]$Prefix, [int]$Ms) {
  $until = (Get-Date).AddMilliseconds($Ms)
  while ((Get-Date) -lt $until) {
    try { $l = $sp.ReadLine().TrimEnd("`r") } catch [TimeoutException] { continue }
    if ($l.StartsWith($Prefix)) { return $l }
  }
  $null
}

# The board's pack, as @packinfo says ($null if it doesn't answer).
function Get-BoardPack($sp) {
  for ($i = 0; $i -lt 10; $i++) {   # the flash takes a moment to mount after a restart
    $sp.DiscardInBuffer()
    $sp.Write("pack info`n")
    $l = Read-BoardLine $sp '@packinfo ' 1500
    if ($l) { return ($l.Substring(10) | ConvertFrom-Json) }
  }
  $null
}

function Invoke-Pack([switch]$IfChanged) {
  $sp = Open-BoardPort
  try {
    $have = Get-BoardPack $sp
    if (-not $have) { throw "The board on $Port didn't answer ""pack info"" (firmware without the setup pack?)." }
    $git = (Get-Command git -ErrorAction SilentlyContinue).Source
    $head = if ($git) { (& $git -C $root rev-parse --short HEAD).Trim() } else { '' }
    if ($IfChanged -and $head -and $have.commit -eq $head) {
      Write-Output "Setup pack on the board is current (commit $head)."
      return
    }
    $pack = New-SetupPack
    $bytes = [IO.File]::ReadAllBytes($pack.Path)
    $sha = (Get-FileHash $pack.Path -Algorithm SHA256).Hash.ToLower()
    if ($pack.Dirty) { Write-Output 'Note: uncommitted changes are not in the setup pack (it holds the last commit).' }
    Write-Output ("Sending the setup pack to the board: {0:N0} KB, commit {1}..." -f ($bytes.Length / 1KB), $pack.Commit)
    $sp.DiscardInBuffer()
    $sp.Write("@packbegin {""size"":$($bytes.Length),""sha"":""$sha"",""commit"":""$($pack.Commit)"",""date"":""$($pack.Date)""}`n")
    $l = Read-BoardLine $sp '@pack' 5000
    if (-not $l -or $l -notmatch '^@packack ') { throw "The board refused the pack: $l" }
    $chunk = 300; $window = 8
    $total = [int][Math]::Ceiling($bytes.Length / $chunk)
    $base = 0; $stalls = 0; $shown = -1
    $started = Get-Date
    while ($base -lt $total) {
      $to = [Math]::Min($base + $window, $total)
      for ($i = $base; $i -lt $to; $i++) {
        $off = $i * $chunk
        $b64 = [Convert]::ToBase64String($bytes, $off, [Math]::Min($chunk, $bytes.Length - $off))
        $sp.Write("@packput {""n"":$i,""d"":""$b64""}`n")
      }
      # The board acks each line with the next one it wants; a gap makes it repeat the gap's number.
      $acked = $base
      $until = (Get-Date).AddSeconds(3)
      while ($acked -lt $to -and (Get-Date) -lt $until) {
        $l = Read-BoardLine $sp '@pack' 300
        if (-not $l) { continue }
        if ($l -match '^@packdone .*"ok":0.*"why":"([^"]*)"') { throw "The board stopped the upload: $($Matches[1])" }
        if ($l -match '^@packack \{"n":(\d+)\}') { $acked = [Math]::Max($acked, [int]$Matches[1]) }
      }
      if ($acked -le $base) {
        $stalls++
        if ($stalls -ge 5) { throw "The upload stalled at line $base of $total." }
      } else { $stalls = 0 }
      $base = $acked
      $pct = [int][Math]::Floor(100 * $base / $total)
      $step = [int][Math]::Floor($pct / 20)
      if ($step -ne $shown) { $shown = $step; Write-Output "  $pct%" }
    }
    $sp.Write("@packend {}`n")
    $l = Read-BoardLine $sp '@packdone ' 30000
    if (-not $l -or $l -notmatch '"ok":1') { throw "The board didn't store the pack: $l" }
    Write-Output ("Setup pack stored on the board ({0:N0} s). A new PC copies it with the board's ""pack script""." -f ((Get-Date) - $started).TotalSeconds)
  } finally {
    $sp.Close()
  }
}

# Anything that needs the serial port pauses the companion first and restarts it after.
$paused = $false
if (@('upload', 'monitor', 'flash', 'erase', 'pack') -contains $Action) { $paused = Stop-Companion }
try {
switch ($Action) {
  'setup-tft' { Invoke-SetupTft }
  'compile'   { Invoke-Compile }
  'upload'    { Invoke-Upload }
  'monitor'   { Invoke-Monitor }
  'flash'     {
    Invoke-Compile; Invoke-Upload; Invoke-Monitor
    # Keep the board's copy of the project current (only when the commit changed).
    try { Invoke-Pack -IfChanged } catch { Write-Output "Setup pack not updated: $($_.Exception.Message)" }
  }
  'pack'      { Invoke-Pack }
  'erase'     {
    # Do this before giving the board away: the firmware holds your WiFi password.
    $esptool = Get-ChildItem (Join-Path $env:LOCALAPPDATA 'Arduino15\packages\esp32\tools\esptool_py') -Recurse -Filter esptool.exe |
      Select-Object -First 1 -ExpandProperty FullName
    if (-not $esptool) { throw 'esptool.exe not found under Arduino15' }
    & $esptool --chip esp32s3 --port $Port erase_flash
  }
}
} finally {
  if ($paused) { Start-Companion }
}
