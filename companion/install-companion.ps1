<#
.SYNOPSIS
  Sets up the HomeWatch companion for the current Windows user. No admin rights needed.

.DESCRIPTION
  Run it once on each PC that has Claude Code (and again after updating the companion;
  re-running is safe and never duplicates anything):
   1. copies homewatch-companion.ps1 to the install folder (default %USERPROFILE%\.homewatch);
   2. backs up your Claude Code user settings to settings.json.homewatch-backup-<date-time>,
      then adds the HomeWatch hook for 7 events, leaving every other setting and hook alone;
   3. adds "HomeWatch companion" to your Run list (HKCU\...\CurrentVersion\Run), so the
      companion starts hidden every time you log in (and removes the older Startup-folder
      shortcut: Windows skipped that one at some logins);
   4. starts the companion now (unless -NoStart).
  If the settings file isn't valid JSON, nothing at all is changed.
  uninstall-companion.ps1 undoes all of it.

  The hook stores only short labels (event, session id start, folder name, tool name and a
  short "what"), never your prompts, file contents, full commands or tool output.

.PARAMETER InstallDir
  Where the companion script is copied. Default: %USERPROFILE%\.homewatch
.PARAMETER SettingsPath
  The Claude Code user settings file. Default: %USERPROFILE%\.claude\settings.json
.PARAMETER StartupDir
  Where an older install put its login shortcut (removed now). Default: your Startup folder.
.PARAMETER NoStart
  Don't start the companion now (it still starts at the next login).

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\install-companion.ps1
#>
[CmdletBinding()]
param(
  [string]$InstallDir = (Join-Path $env:USERPROFILE '.homewatch'),
  [string]$SettingsPath = (Join-Path $env:USERPROFILE '.claude\settings.json'),
  [string]$StartupDir = [Environment]::GetFolderPath('Startup'),
  [switch]$NoStart
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Off

$Inv        = [Globalization.CultureInfo]::InvariantCulture
$Utf8NoBom  = New-Object Text.UTF8Encoding $false
$HookMarker = '$hw=''HomeWatch'';'
$HookEvents = @('SessionStart', 'UserPromptSubmit', 'PreToolUse', 'PermissionRequest', 'Notification', 'Stop', 'SessionEnd')
$ShortcutName = 'HomeWatch companion.lnk'
$RunKey       = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$RunName      = 'HomeWatch companion'   # the companion's PC watch knows this entry (same name and command)
$OldDataDir   = Join-Path $env:LOCALAPPDATA 'HomeWatch'   # before 2026-12-04; moved because apps can keep AppData private

# The hook, as ONE line of PowerShell given to Claude Code as command text (no .ps1 file,
# because a PC's execution policy may block script files but not -Command text).
# It reads the event JSON from stdin and appends one short line to
# %USERPROFILE%\.homewatch\claude-events.jsonl (emptied first once it passes 256 KB).
# It never stores the prompt, file contents, a full command or tool output, prints nothing
# and always exits 0. It contains no double quotes, %, &, |, < or >, so no layer of
# command-line quoting can mangle it. The lines below are joined without separators.
$HookSource = @'
$hw='HomeWatch';
try{
$ErrorActionPreference='Stop';
$ms=New-Object IO.MemoryStream;
[Console]::OpenStandardInput().CopyTo($ms);
$d=ConvertFrom-Json ([Text.Encoding]::UTF8.GetString($ms.ToArray()).TrimStart([char]0xFEFF));
function hwCut($s,$n){if($null -eq $s){return ''};$s=(([string]$s) -replace '[\x00-\x1f]',' ').Trim();if($s.Length -gt $n){$s=$s.Substring(0,$n)};return $s};
function hwLeaf($p){if(-not $p){return ''};$p=([string]$p).TrimEnd([char]92,[char]47);$i=$p.LastIndexOfAny([char[]](92,47));if($i -ge 0){$p=$p.Substring($i+1)};return $p};
$e=[string]$d.hook_event_name;$tn=[string]$d.tool_name;$ti=$d.tool_input;$ev='';$tool='';$what='';
if($e -eq 'SessionStart'){$ev='start';$what=$d.source}
elseif($e -eq 'UserPromptSubmit'){$ev='busy'}
elseif($e -eq 'PreToolUse'){$ev='tool'}
elseif($e -eq 'PermissionRequest'){$ev='wait'}
elseif($e -eq 'Notification'){$what=[string]$d.notification_type;if($what -eq 'permission_prompt'){$ev='wait'}elseif($what -eq 'idle_prompt'){$ev='idle'}else{$ev='note'}}
elseif($e -eq 'Stop'){$ev='done'}
elseif($e -eq 'SessionEnd'){$ev='end';$what=$d.reason};
if(-not $ev){exit 0};
if($tn){$tool=$tn -replace '^mcp__.+?__','';
if($tn -eq 'Bash' -or $tn -eq 'PowerShell'){if($ti.description){$what=$ti.description}else{$c=([string]$ti.command) -replace '^\s*([A-Za-z_]\w*=\S*\s+)+','';$c=$c.TrimStart([char[]](32,9,38,46,40));if($c -match '^[\x22\x27]([^\x22\x27]*)'){$w=$Matches[1]}else{$w=($c -split '[\s;()\x22\x27\x26\x7c\x3c\x3e]')[0]};$w=hwLeaf $w;if($w -match '[=$]'){$w=''};$what=$w}}
elseif(@('Edit','Write','Read','MultiEdit') -contains $tn){$what=hwLeaf $ti.file_path}
elseif($tn -eq 'NotebookEdit'){$what=hwLeaf $ti.notebook_path}
elseif($tn -eq 'Grep' -or $tn -eq 'Glob'){$what=hwCut $ti.pattern 30}
elseif($tn -eq 'WebFetch'){try{$what=([Uri][string]$ti.url).Host}catch{$what=''}}
elseif($tn -eq 'Agent' -or $tn -eq 'Task'){$what=$ti.description}
else{$what=''}};
$dir=Join-Path $env:USERPROFILE '.homewatch';
$null=[IO.Directory]::CreateDirectory($dir);
$f=Join-Path $dir 'claude-events.jsonl';
$o=[ordered]@{t=[DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds();ev=$ev;sid=(hwCut $d.session_id 6);dir=(hwCut (hwLeaf $d.cwd) 24);tool=(hwCut $tool 16);what=(hwCut $what 40)};
$b=[Text.Encoding]::UTF8.GetBytes((ConvertTo-Json -InputObject $o -Compress)+[char]10);
for($i=0;$i -lt 40;$i++){try{$m=[IO.FileMode]::Append;$fi=New-Object IO.FileInfo $f;if($fi.Exists -and $fi.Length -gt 262144){$m=[IO.FileMode]::Create};$fs=[IO.File]::Open($f,$m,[IO.FileAccess]::Write,[IO.FileShare]::Read);try{$fs.Write($b,0,$b.Length)}finally{$fs.Dispose()};break}catch{Start-Sleep -Milliseconds 25}}
}catch{};
exit 0
'@
$HookCommand = (($HookSource -split "`r?`n") | ForEach-Object { $_.Trim() }) -join ''
if ($HookCommand -match '["%&|<>]' -or -not $HookCommand.StartsWith($HookMarker)) { throw 'Internal error: the hook command text is malformed.' }

# ------------------------------------------------------------------ helpers (same in uninstall-companion.ps1)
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
  # Our own writer: Windows PowerShell 5.1's ConvertTo-Json cuts deep objects, can turn
  # arrays into {"value":[...],"Count":n} and escapes ' < > & as ' etc.
  $inner = $Indent + '  '
  if ($null -eq $Value) { return 'null' }
  if ($Value -is [string] -or $Value -is [char]) { return (Get-JsonString ([string]$Value)) }
  if ($Value -is [bool]) { if ($Value) { return 'true' } else { return 'false' } }
  if ($Value -is [datetime]) { return (Get-JsonString $Value.ToString('o', $Inv)) }
  if ($Value -is [double] -or $Value -is [single]) { return $Value.ToString('R', $Inv) }
  if ($Value -is [ValueType]) { return [Convert]::ToString($Value, $Inv) }   # ints, decimal, BigInteger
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
  if ($cmd.Parameters.ContainsKey('DateKind')) { return (ConvertFrom-Json -InputObject $Text -DateKind String) }   # PowerShell 7.5+
  ConvertFrom-Json -InputObject $Text
}

function Read-Settings([string]$Path) {
  # Returns @{ Exists; Object }. Throws, changing nothing, if the file isn't a JSON object.
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return @{ Exists = $false; Object = ([pscustomobject]@{}) } }
  $text = [IO.File]::ReadAllText($Path)
  if (-not $text.Trim()) { return @{ Exists = $true; Object = ([pscustomobject]@{}) } }
  try { $obj = ConvertFrom-JsonText $text }
  catch { throw "$Path isn't valid JSON, so it was left exactly as it is. Fix it (or move it away) and run this again. Parser said: $($_.Exception.Message)" }
  if ($obj -isnot [System.Management.Automation.PSCustomObject]) { throw "$Path doesn't contain a JSON object ({ ... }), so it was left exactly as it is." }
  if ($obj.PSObject.Properties['hooks'] -and $null -ne $obj.hooks -and $obj.hooks -isnot [System.Management.Automation.PSCustomObject]) {
    throw "In $Path, ""hooks"" isn't a JSON object, so the file was left exactly as it is."
  }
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
  # Removes only hook entries whose command carries our marker; a matcher group is dropped
  # only if it held nothing but ours, an event only if nothing else is left in it.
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
  # The settings as JSON text with our entries (and an empty "hooks") taken out:
  # equal before and after = every other setting and hook survived untouched.
  $null = Remove-OurHooks $Settings
  $hp = $Settings.PSObject.Properties['hooks']
  if ($hp -and $hp.Value -is [System.Management.Automation.PSCustomObject] -and @($hp.Value.PSObject.Properties).Count -eq 0) { $Settings.PSObject.Properties.Remove('hooks') }
  ConvertTo-PrettyJson $Settings
}

function Save-Settings($Settings, [string]$Path) {
  # Writes UTF-8 without BOM via a temp file, then re-reads and parses the result.
  $json = (ConvertTo-PrettyJson $Settings) + "`n"
  $dir = Split-Path -Parent $Path
  if ($dir -and -not (Test-Path -LiteralPath $dir)) { $null = New-Item -ItemType Directory -Force -Path $dir }
  $tmp = "$Path.homewatch-tmp"
  [IO.File]::WriteAllText($tmp, $json, $Utf8NoBom)
  $null = ConvertFrom-JsonText ([IO.File]::ReadAllText($tmp))     # never put unparseable text in place
  if (Test-Path -LiteralPath $Path) {
    try { [IO.File]::Replace($tmp, $Path, $null) }
    catch { [IO.File]::Copy($tmp, $Path, $true); [IO.File]::Delete($tmp) }
  } else { [IO.File]::Move($tmp, $Path) }
  ConvertFrom-JsonText ([IO.File]::ReadAllText($Path))
}

function Backup-Settings([string]$Path) {
  $backup = '{0}.homewatch-backup-{1}' -f $Path, (Get-Date).ToString('yyyyMMdd-HHmmss', $Inv)
  Copy-Item -LiteralPath $Path -Destination $backup -Force
  $backup
}

function Get-CompanionProcesses {
  @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe' OR Name='pwsh.exe'" -ErrorAction SilentlyContinue |
    Where-Object { $_.ProcessId -ne $PID -and [string]$_.CommandLine -like '*homewatch-companion.ps1*' })
}

function Stop-Companion {
  # Ask nicely through the stop-request file, then end whatever is still running.
  $procs = @(Get-CompanionProcesses)   # @(): a single process comes back unrolled, and its .Count is empty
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
  # Runs PowerShell code in a process started through WMI, outside any app's private
  # storage. The Claude desktop app keeps registry and AppData changes made from inside
  # it (its terminals and Claude Code's commands) to itself, so Windows' own login
  # never saw a Run entry or Startup shortcut written from there (found 2026-12-04).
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

# ------------------------------------------------------------------ install
$changes = New-Object 'Collections.Generic.List[string]'
$notes   = New-Object 'Collections.Generic.List[string]'
$psExe   = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'

Write-Host 'HomeWatch companion - install' -ForegroundColor Cyan
try {
  $source = Join-Path $PSScriptRoot 'homewatch-companion.ps1'
  if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "homewatch-companion.ps1 must be in the same folder as this installer ($PSScriptRoot)." }
  $InstallDir   = [IO.Path]::GetFullPath($InstallDir)
  $SettingsPath = [IO.Path]::GetFullPath($SettingsPath)
  $StartupDir   = [IO.Path]::GetFullPath($StartupDir)
  $target   = Join-Path $InstallDir 'homewatch-companion.ps1'
  $shortcut = Join-Path $StartupDir $ShortcutName
  $argLine  = '-WindowStyle Hidden -NoProfile -ExecutionPolicy Bypass -File "{0}"' -f $target

  # 1. Read the settings first: a broken file stops us before anything has changed.
  $settings = Read-Settings $SettingsPath
  $baseline = Get-OtherContent (Read-Settings $SettingsPath).Object
  if (-not (Test-Path -LiteralPath (Split-Path -Parent $SettingsPath))) {
    $notes.Add("There was no $(Split-Path -Parent $SettingsPath) folder: is Claude Code set up for this Windows user?")
  }

  # 2. Stop a running companion so the new copy takes over.
  $stopped = Stop-Companion
  if ($stopped -gt 0) { $changes.Add("Stopped the running companion ($stopped process(es)).") }

  # 3. Copy the companion (and, once, what the old %LOCALAPPDATA%\HomeWatch folder held:
  # saved networks, data use, PC watch, the board's backup, logs; nothing there is overwritten).
  $null = New-Item -ItemType Directory -Force -Path $InstallDir
  if ((Test-Path -LiteralPath $OldDataDir -PathType Container) -and [IO.Path]::GetFullPath($OldDataDir) -ne $InstallDir) {
    $moved = 0
    foreach ($f in @(Get-ChildItem -LiteralPath $OldDataDir -File -Force)) {
      if ($f.Name -in 'homewatch-companion.ps1', 'oui.txt', 'stop-request') { continue }
      $dest = Join-Path $InstallDir $f.Name
      if (-not (Test-Path -LiteralPath $dest)) { Copy-Item -LiteralPath $f.FullName -Destination $dest; $moved++ }
    }
    if ($moved) { $changes.Add("Copied $moved saved file(s) from the old folder $OldDataDir (left there; delete it when you like)") }
  }
  if ([IO.Path]::GetFullPath($source) -ne $target) {
    Copy-Item -LiteralPath $source -Destination $target -Force
    $changes.Add("Copied homewatch-companion.ps1 to $target")
    # Hardware makers (the IEEE's public list), for naming devices on LAN devices.
    $oui = Join-Path $PSScriptRoot 'oui.txt'
    if (Test-Path -LiteralPath $oui -PathType Leaf) {
      Copy-Item -LiteralPath $oui -Destination (Join-Path $InstallDir 'oui.txt') -Force
      $changes.Add('Copied oui.txt (hardware makers list)')
    }
  } else { $notes.Add("The companion already runs from $target; nothing to copy.") }

  # 4. Claude Code hook.
  $obj = $settings.Object
  if ($settings.Exists) {
    $backup = Backup-Settings $SettingsPath
    $changes.Add("Backed up $SettingsPath to $backup")
  }
  $old = Remove-OurHooks $obj
  if (-not $obj.PSObject.Properties['hooks'] -or $null -eq $obj.hooks) {
    if ($obj.PSObject.Properties['hooks']) { $obj.PSObject.Properties.Remove('hooks') }
    $obj | Add-Member -NotePropertyName 'hooks' -NotePropertyValue ([pscustomobject]@{})
  }
  foreach ($ev in $HookEvents) {
    $entry = [pscustomobject][ordered]@{ type = 'command'; command = $HookCommand; shell = 'powershell'; async = $true; timeout = 30 }
    $group = [pscustomobject][ordered]@{ matcher = ''; hooks = [object[]]@($entry) }
    $p = $obj.hooks.PSObject.Properties[$ev]
    if ($p) { $p.Value = [object[]](@($p.Value) + $group) }
    else { $obj.hooks | Add-Member -NotePropertyName $ev -NotePropertyValue ([object[]]@($group)) }
  }
  $problem = $null
  try {
    $check = Save-Settings $obj $SettingsPath
    $count = Get-OurHookCount $check
    if ($count -ne $HookEvents.Count) { $problem = "it holds $count HomeWatch hook entries instead of $($HookEvents.Count)" }
    elseif ((Get-OtherContent $check) -ne $baseline) { $problem = 'the other settings no longer match the original' }
  } catch { $problem = $_.Exception.Message }
  if ($problem) {
    Remove-Item -LiteralPath "$SettingsPath.homewatch-tmp" -Force -ErrorAction SilentlyContinue
    if ($settings.Exists) { Copy-Item -LiteralPath $backup -Destination $SettingsPath -Force; $what = 'the backup was put back' }
    else { Remove-Item -LiteralPath $SettingsPath -Force -ErrorAction SilentlyContinue; $what = 'the new file was removed' }
    throw "Checking $SettingsPath after writing it failed ($problem); $what."
  }
  if ($old -gt 0) { $changes.Add("Refreshed the HomeWatch hook in $SettingsPath (replaced $old old entries) for: $($HookEvents -join ', ')") }
  else { $changes.Add("Added the HomeWatch hook to $SettingsPath for: $($HookEvents -join ', ')") }
  $changes.Add('Re-read the settings file: valid JSON, one HomeWatch entry per event, everything else identical to before.')

  # 5. Start at login: the user's Run list, written from a helper outside this process
  # (see Invoke-Outside), which also removes the older Startup-folder shortcut.
  $runCmd = '"{0}" {1}' -f $psExe, $argLine
  Remove-ItemProperty -Path $RunKey -Name $RunName -ErrorAction SilentlyContinue   # a copy only this app could see
  if (Test-Path -LiteralPath $shortcut) { Remove-Item -LiteralPath $shortcut -Force }
  $check = Join-Path $InstallDir 'login-entry-check.txt'
  Remove-Item -LiteralPath $check -Force -ErrorAction SilentlyContinue
  Invoke-Outside (@(
      '$k = ' + (ConvertTo-Quoted $RunKey)
      'if (-not (Test-Path -LiteralPath $k)) { $null = New-Item -Path $k }'   # never -Force: it would empty an existing key
      'Set-ItemProperty -Path $k -Name ' + (ConvertTo-Quoted $RunName) + ' -Value ' + (ConvertTo-Quoted $runCmd) + ' -Type String'
      'Remove-Item -LiteralPath ' + (ConvertTo-Quoted $shortcut) + ' -Force -ErrorAction SilentlyContinue'
      '$v = [string](Get-ItemProperty -Path $k -Name ' + (ConvertTo-Quoted $RunName) + ').' + (ConvertTo-Quoted $RunName)
      '$s = Test-Path -LiteralPath ' + (ConvertTo-Quoted $shortcut)
      '[IO.File]::WriteAllText(' + (ConvertTo-Quoted $check) + ', "$v`n$s")'
    ) -join "`n")
  $seen = if (Test-Path -LiteralPath $check) { @([IO.File]::ReadAllText($check) -split "`n") } else { @() }
  Remove-Item -LiteralPath $check -Force -ErrorAction SilentlyContinue
  if ($seen.Count -lt 2 -or $seen[0] -ne $runCmd) { throw "Writing the login entry to $RunKey didn't stick (checked from outside this app)." }
  $changes.Add("Set the login entry ""$RunName"" in $RunKey (checked from outside this app)")
  $changes.Add("  it runs: $runCmd")
  if ($seen[1] -eq 'True') { $notes.Add("Couldn't remove the older login shortcut $shortcut; delete it by hand so the companion doesn't start twice.") }

  # 6. Start it now.
  if ($NoStart) {
    $notes.Add('Not started now (-NoStart); it starts at your next login.')
  } else {
    # start-companion.ps1 starts it outside this window's job: started from an app such as
    # Claude (or its terminal), a plain Start-Process companion would end when that app closes.
    $starter = Join-Path $PSScriptRoot 'start-companion.ps1'
    if (Test-Path -LiteralPath $starter) {
      $said = & $starter -Script $target
      $changes.Add(([string]($said | Select-Object -Last 1)).Replace('Started the HomeWatch companion', 'Started the companion'))
    } else {
      $proc = Start-Process -FilePath $psExe -ArgumentList $argLine -WindowStyle Hidden -PassThru
      $changes.Add("Started the companion (process $($proc.Id)).")
    }
  }

  try {
    $gpo = @('MachinePolicy', 'UserPolicy' | ForEach-Object { [string](Get-ExecutionPolicy -Scope $_) } | Where-Object { $_ -in 'Restricted', 'AllSigned' })
    if ($gpo) { $notes.Add("Group Policy sets the PowerShell execution policy to $($gpo[0]); that overrides -ExecutionPolicy Bypass, so the companion script may be blocked here. The hook still works.") }
  } catch {}
} catch {
  Write-Host ''
  Write-Host "Install stopped: $($_.Exception.Message)" -ForegroundColor Red
  if ($changes.Count -gt 0) { Write-Host 'Changes made before it stopped:'; foreach ($c in $changes) { Write-Host "  - $c" } }
  else { Write-Host 'Nothing was changed.' }
  exit 1
}

Write-Host ''
Write-Host 'Changes:' -ForegroundColor Green
foreach ($c in $changes) { Write-Host "  - $c" }
foreach ($n in $notes) { Write-Host "  Note: $n" -ForegroundColor Yellow }
Write-Host ''
Write-Host "Claude Code sessions pick up the hook by themselves; if the board's Claude page stays empty, restart Claude Code."
Write-Host "Logs: $(Join-Path $env:USERPROFILE '.homewatch') (companion.log, board.log). Undo with uninstall-companion.ps1."
exit 0
