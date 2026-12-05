<#
.SYNOPSIS
  Removes the HomeWatch companion for the current Windows user. No admin rights needed.

.DESCRIPTION
   1. stops the companion (asks it through the stop-request file, then ends it if needed);
   2. removes the "HomeWatch companion" login entry from your Run list (and the older
      "HomeWatch companion.lnk" Startup-folder shortcut, if there is one);
   3. backs up your Claude Code user settings (settings.json.homewatch-backup-<date-time>)
      and removes only the HomeWatch hook entries; every other setting and hook stays;
   4. deletes the companion's files (script, event file, logs) and the install folder.
  Use the same -InstallDir / -SettingsPath / -StartupDir you installed with, if you changed them.
  If the settings file isn't valid JSON, nothing at all is changed.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\uninstall-companion.ps1
#>
[CmdletBinding()]
param(
  [string]$InstallDir = (Join-Path $env:USERPROFILE '.homewatch'),
  [string]$SettingsPath = (Join-Path $env:USERPROFILE '.claude\settings.json'),
  [string]$StartupDir = [Environment]::GetFolderPath('Startup')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Off

$Inv          = [Globalization.CultureInfo]::InvariantCulture
$Utf8NoBom    = New-Object Text.UTF8Encoding $false
$HookMarker   = '$hw=''HomeWatch'';'
$ShortcutName = 'HomeWatch companion.lnk'
$RunKey       = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$RunName      = 'HomeWatch companion'
$OldDataDir   = Join-Path $env:LOCALAPPDATA 'HomeWatch'   # used before 2026-12-04
# Only these are deleted; a folder is removed only once it is empty.
$OurFiles     = @('homewatch-companion.ps1', 'claude-events.jsonl', 'companion.log', 'companion.log.1', 'board.log', 'board.log.1', 'stop-request')

# ------------------------------------------------------------------ helpers (same as install-companion.ps1)
function Get-JsonString([string]$s) {
  $evaluator = [Text.RegularExpressions.MatchEvaluator] {
    param($m)
    switch ($m.Value) {
      '\' { '\\' }
      '"' { '\"' }
      "`n" { '\n' }
      "`r" { '\r' }
      "`t" { '\t' }
      default { '\u{0:x4}' -f [int][char]$m.Value }
    }
  }
  '"' + [regex]::Replace($s, '[\\"\x00-\x1f]', $evaluator) + '"'
}

function ConvertTo-PrettyJson($Value, [string]$Indent = '') {
  $inner = $Indent + '  '
  if ($null -eq $Value) { return 'null' }
  if ($Value -is [string] -or $Value -is [char]) { return (Get-JsonString ([string]$Value)) }
  if ($Value -is [bool]) { if ($Value) { return 'true' } else { return 'false' } }
  if ($Value -is [datetime]) { return (Get-JsonString $Value.ToString('o', $Inv)) }
  if ($Value -is [double] -or $Value -is [single]) { return $Value.ToString('R', $Inv) }
  if ($Value -is [ValueType]) { return [Convert]::ToString($Value, $Inv) }
  if ($Value -is [System.Management.Automation.PSCustomObject]) {
    $props = @($Value.PSObject.Properties | Where-Object { $_.MemberType -eq 'NoteProperty' })
    if ($props.Count -eq 0) { return '{}' }
    $parts = foreach ($p in $props) { $inner + (Get-JsonString $p.Name) + ': ' + (ConvertTo-PrettyJson $p.Value $inner) }
    return "{`n" + ($parts -join ",`n") + "`n$Indent}"
  }
  if ($Value -is [Collections.IDictionary]) {
    if ($Value.Count -eq 0) { return '{}' }
    $parts = foreach ($k in $Value.Keys) { $inner + (Get-JsonString ([string]$k)) + ': ' + (ConvertTo-PrettyJson $Value[$k] $inner) }
    return "{`n" + ($parts -join ",`n") + "`n$Indent}"
  }
  if ($Value -is [Collections.IEnumerable]) {
    $parts = @(foreach ($x in $Value) { $inner + (ConvertTo-PrettyJson $x $inner) })
    if ($parts.Count -eq 0) { return '[]' }
    return "[`n" + ($parts -join ",`n") + "`n$Indent]"
  }
  return (Get-JsonString ([string]$Value))
}

function ConvertFrom-JsonText([string]$Text) {
  $cmd = Get-Command ConvertFrom-Json
  if ($cmd.Parameters.ContainsKey('DateKind')) { return (ConvertFrom-Json -InputObject $Text -DateKind String) }
  ConvertFrom-Json -InputObject $Text
}

function Read-Settings([string]$Path) {
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return @{ Exists = $false; Object = ([pscustomobject]@{}) } }
  $text = [IO.File]::ReadAllText($Path)
  if (-not $text.Trim()) { return @{ Exists = $true; Object = ([pscustomobject]@{}) } }
  try { $obj = ConvertFrom-JsonText $text }
  catch { throw "$Path isn't valid JSON, so it was left exactly as it is (and nothing else was changed either). Fix it and run this again. Parser said: $($_.Exception.Message)" }
  if ($obj -isnot [System.Management.Automation.PSCustomObject]) { throw "$Path doesn't contain a JSON object ({ ... }), so nothing was changed." }
  @{ Exists = $true; Object = $obj }
}

function Test-OurHook($h) {
  $h -is [System.Management.Automation.PSCustomObject] -and $h.PSObject.Properties['command'] -and ([string]$h.command).Contains($HookMarker)
}

function Get-OurHookCount($Settings) {
  $n = 0
  $hp = $Settings.PSObject.Properties['hooks']
  if (-not $hp -or $hp.Value -isnot [System.Management.Automation.PSCustomObject]) { return 0 }
  foreach ($evp in $hp.Value.PSObject.Properties) {
    foreach ($g in @($evp.Value)) {
      if ($g -is [System.Management.Automation.PSCustomObject] -and $g.PSObject.Properties['hooks']) {
        foreach ($h in @($g.hooks)) { if (Test-OurHook $h) { $n++ } }
      }
    }
  }
  $n
}

function Remove-OurHooks($Settings) {
  $removed = 0
  $hp = $Settings.PSObject.Properties['hooks']
  if (-not $hp -or $hp.Value -isnot [System.Management.Automation.PSCustomObject]) { return 0 }
  $hooks = $hp.Value
  foreach ($evp in @($hooks.PSObject.Properties)) {
    $groups = @($evp.Value)
    $kept = New-Object Collections.ArrayList
    $changed = $false
    foreach ($g in $groups) {
      if ($g -is [System.Management.Automation.PSCustomObject] -and $g.PSObject.Properties['hooks'] -and $null -ne $g.hooks) {
        $all = @($g.hooks)
        $keep = @($all | Where-Object { -not (Test-OurHook $_) })
        if ($keep.Count -lt $all.Count) {
          $removed += $all.Count - $keep.Count
          $changed = $true
          if ($keep.Count -eq 0) { continue }
          $g.hooks = [object[]]$keep
        }
      }
      [void]$kept.Add($g)
    }
    if ($changed) {
      if ($kept.Count -eq 0) { $hooks.PSObject.Properties.Remove($evp.Name) }
      else { $evp.Value = [object[]]$kept.ToArray() }
    }
  }
  if ($removed -gt 0 -and @($hooks.PSObject.Properties).Count -eq 0) { $Settings.PSObject.Properties.Remove('hooks') }
  $removed
}

function Get-OtherContent($Settings) {
  $null = Remove-OurHooks $Settings
  $hp = $Settings.PSObject.Properties['hooks']
  if ($hp -and $hp.Value -is [System.Management.Automation.PSCustomObject] -and @($hp.Value.PSObject.Properties).Count -eq 0) { $Settings.PSObject.Properties.Remove('hooks') }
  ConvertTo-PrettyJson $Settings
}

function Save-Settings($Settings, [string]$Path) {
  $json = (ConvertTo-PrettyJson $Settings) + "`n"
  $tmp = "$Path.homewatch-tmp"
  [IO.File]::WriteAllText($tmp, $json, $Utf8NoBom)
  $null = ConvertFrom-JsonText ([IO.File]::ReadAllText($tmp))
  try { [IO.File]::Replace($tmp, $Path, $null) }
  catch { [IO.File]::Copy($tmp, $Path, $true); [IO.File]::Delete($tmp) }
  ConvertFrom-JsonText ([IO.File]::ReadAllText($Path))
}

function Get-CompanionProcesses {
  @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe' OR Name='pwsh.exe'" -ErrorAction SilentlyContinue |
    Where-Object { $_.ProcessId -ne $PID -and [string]$_.CommandLine -like '*homewatch-companion.ps1*' })
}

function Stop-Companion {
  $procs = @(Get-CompanionProcesses)
  if ($procs.Count -eq 0) { return 0 }
  # An older companion watches the old folder for its stop request: ask in both.
  $stops = @(foreach ($d in (Join-Path $env:USERPROFILE '.homewatch'), $OldDataDir) {
      if (Test-Path -LiteralPath $d -PathType Container) { $s = Join-Path $d 'stop-request'; [IO.File]::WriteAllText($s, 'stop'); $s } })
  for ($i = 0; $i -lt 40; $i++) {
    if (-not @($procs | Where-Object { Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue })) { break }
    Start-Sleep -Milliseconds 200
  }
  foreach ($p in $procs) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
  foreach ($s in $stops) { if (Test-Path -LiteralPath $s) { Remove-Item -LiteralPath $s -Force -ErrorAction SilentlyContinue } }
  $procs.Count
}

function Invoke-Outside([string]$Script, [int]$TimeoutMs = 30000) {
  # Same as in install-companion.ps1: runs PowerShell code in a process started through
  # WMI, outside any app's private storage (the Claude desktop app keeps registry and
  # AppData changes made from inside it to itself).
  $psExe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
  $enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($Script))
  $r = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{
    CommandLine = ('"{0}" -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand {1}' -f $psExe, $enc) }
  if ($r.ReturnValue -ne 0) { throw "Couldn't start a helper process through WMI (it returned $($r.ReturnValue))." }
  $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMs)
  while (Get-Process -Id $r.ProcessId -ErrorAction SilentlyContinue) {
    if ([DateTime]::UtcNow -gt $deadline) { throw 'The helper process took too long.' }
    Start-Sleep -Milliseconds 100
  }
}

function ConvertTo-Quoted([string]$s) { "'" + $s.Replace("'", "''") + "'" }   # a PowerShell string literal

function Remove-OurFolder([string]$Dir) {
  if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { return }
  $n = 0
  foreach ($f in $OurFiles) {
    $p = Join-Path $Dir $f
    if (Test-Path -LiteralPath $p) {
      try { Remove-Item -LiteralPath $p -Force; $n++ } catch { $notes.Add("Couldn't delete $p ($($_.Exception.Message)).") }
    }
  }
  if ($n -gt 0) { $changes.Add("Deleted $n HomeWatch file(s) from $Dir") }
  $left = @(Get-ChildItem -LiteralPath $Dir -Force)
  if ($left.Count -eq 0) { Remove-Item -LiteralPath $Dir -Force; $changes.Add("Removed the folder $Dir") }
  else { $notes.Add("Kept $Dir because it holds other files: $(($left | Select-Object -First 5 | ForEach-Object Name) -join ', ')") }
}

# ------------------------------------------------------------------ uninstall
$changes = New-Object 'Collections.Generic.List[string]'
$notes   = New-Object 'Collections.Generic.List[string]'

Write-Host 'HomeWatch companion - uninstall' -ForegroundColor Cyan
try {
  $InstallDir   = [IO.Path]::GetFullPath($InstallDir)
  $SettingsPath = [IO.Path]::GetFullPath($SettingsPath)
  $StartupDir   = [IO.Path]::GetFullPath($StartupDir)
  $dataDir      = [IO.Path]::GetFullPath((Join-Path $env:USERPROFILE '.homewatch'))

  # Read the settings first: a broken file stops us before anything has changed.
  $settings = Read-Settings $SettingsPath
  $baseline = Get-OtherContent (Read-Settings $SettingsPath).Object

  # 1. Stop the companion.
  $stopped = Stop-Companion
  if ($stopped -gt 0) { $changes.Add("Stopped the companion ($stopped process(es)).") }
  else { $notes.Add('The companion was not running.') }

  # 2. Login entry (Run list), and the older Startup-folder shortcut.
  # Both here and from a helper outside this process (see Invoke-Outside).
  $shortcut = Join-Path $StartupDir $ShortcutName
  Remove-ItemProperty -Path $RunKey -Name $RunName -ErrorAction SilentlyContinue
  if (Test-Path -LiteralPath $shortcut) { Remove-Item -LiteralPath $shortcut -Force }
  try {
    Invoke-Outside (@(
        '$k = ' + (ConvertTo-Quoted $RunKey)
        '$had = $null -ne (Get-ItemProperty -Path $k -Name ' + (ConvertTo-Quoted $RunName) + ' -ErrorAction SilentlyContinue)'
        'Remove-ItemProperty -Path $k -Name ' + (ConvertTo-Quoted $RunName) + ' -ErrorAction SilentlyContinue'
        'Remove-Item -LiteralPath ' + (ConvertTo-Quoted $shortcut) + ' -Force -ErrorAction SilentlyContinue'
        '$left = ($null -ne (Get-ItemProperty -Path $k -Name ' + (ConvertTo-Quoted $RunName) + ' -ErrorAction SilentlyContinue)) -or (Test-Path -LiteralPath ' + (ConvertTo-Quoted $shortcut) + ')'
        '[IO.File]::WriteAllText(' + (ConvertTo-Quoted (Join-Path $env:USERPROFILE "homewatch-uninstall-$PID.txt")) + ', "$had`n$left")'
      ) -join "`n")
    $check = Join-Path $env:USERPROFILE "homewatch-uninstall-$PID.txt"   # the user folder is the same inside and outside
    $seen = if (Test-Path -LiteralPath $check) { @([IO.File]::ReadAllText($check) -split "`n") } else { @() }
    Remove-Item -LiteralPath $check -Force -ErrorAction SilentlyContinue
    if ($seen.Count -ge 2 -and $seen[1] -eq 'False') { $changes.Add("Removed the login entry ""$RunName"" from $RunKey and any older login shortcut (checked from outside this app)") }
    else { $notes.Add("Couldn't confirm the login entry ""$RunName"" in $RunKey is gone: check Settings > Apps > Startup.") }
  } catch { $notes.Add("Couldn't remove the login entry from outside this app ($($_.Exception.Message)): check Settings > Apps > Startup.") }

  # 3. Claude Code hook.
  $obj = $settings.Object
  $ours = Get-OurHookCount $obj
  if ($ours -gt 0) {
    $backup = '{0}.homewatch-backup-{1}' -f $SettingsPath, (Get-Date).ToString('yyyyMMdd-HHmmss', $Inv)
    Copy-Item -LiteralPath $SettingsPath -Destination $backup -Force
    $changes.Add("Backed up $SettingsPath to $backup")
    $removed = Remove-OurHooks $obj
    $problem = $null
    try {
      $check = Save-Settings $obj $SettingsPath
      $left = Get-OurHookCount $check
      if ($left -ne 0) { $problem = "$left HomeWatch entries are still there" }
      elseif ((Get-OtherContent $check) -ne $baseline) { $problem = 'the other settings no longer match the original' }
    } catch { $problem = $_.Exception.Message }
    if ($problem) {
      Remove-Item -LiteralPath "$SettingsPath.homewatch-tmp" -Force -ErrorAction SilentlyContinue
      Copy-Item -LiteralPath $backup -Destination $SettingsPath -Force
      throw "Checking $SettingsPath after writing it failed ($problem); the backup was put back."
    }
    $changes.Add("Removed $removed HomeWatch hook entries from $SettingsPath")
    $changes.Add('Re-read the settings file: valid JSON, no HomeWatch entries, everything else identical to before.')
  } else {
    $notes.Add("No HomeWatch hook entries in $SettingsPath; left it untouched.")
  }

  # 4. The firewall rules from allow-peers.ps1 (removing them needs admin: just say so).
  if (Get-NetFirewallRule -DisplayName 'HomeWatch: Claude sessions from your other PCs', 'HomeWatch: device announcements (new-device watch)' -ErrorAction SilentlyContinue) {
    $notes.Add('The firewall rules from allow-peers.ps1 are still there: remove them with companion\allow-peers.ps1 -Remove.')
  }

  # 5. Files and folder.
  Remove-OurFolder $InstallDir
  if ($dataDir -ne $InstallDir) { Remove-OurFolder $dataDir }
  Remove-OurFolder $OldDataDir   # the folder used before 2026-12-04
} catch {
  Write-Host ''
  Write-Host "Uninstall stopped: $($_.Exception.Message)" -ForegroundColor Red
  if ($changes.Count -gt 0) { Write-Host 'Changes made before it stopped:'; foreach ($c in $changes) { Write-Host "  - $c" } }
  else { Write-Host 'Nothing was changed.' }
  exit 1
}

Write-Host ''
Write-Host 'Changes:' -ForegroundColor Green
if ($changes.Count -eq 0) { Write-Host '  (none: nothing of the companion was left to remove)' }
foreach ($c in $changes) { Write-Host "  - $c" }
foreach ($n in $notes) { Write-Host "  Note: $n" -ForegroundColor Yellow }
Write-Host ''
Write-Host 'A Claude Code session that is already open may still run the old hook until it reloads its settings,'
Write-Host 'which can re-create %USERPROFILE%\.homewatch\claude-events.jsonl; restart Claude Code to be sure.'
exit 0
