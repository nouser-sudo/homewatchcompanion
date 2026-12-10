# HomeWatch: keeps another PC's HomeWatch folder a git copy of the main
# repository, with the board's setup pack as the courier (no network, nothing
# pushed anywhere). Every flash from the main PC refreshes the pack
# (tools\hw.ps1 pack does it without flashing).
#
# On the other PC, with the board plugged in and the companion closed:
#   1. powershell -ExecutionPolicy Bypass -File pull-pack.ps1 -Out $env:TEMP\hwpack
#   2. powershell -ExecutionPolicy Bypass -File $env:TEMP\hwpack\HomeWatch\tools\sync-from-pack.ps1 -Repo <your HomeWatch folder>
#
# First run: makes the folder a git repository at the pack's commit. Nothing is
# overwritten: files that differ from that commit show in "git status".
# Later runs: moves it forward to the pack's commit. It never merges or
# overwrites: if this PC has its own commits or edits in the way, it stops and
# says so (send those back as a patch, SETUP.md "If you change anything").
param(
  [Parameter(Mandatory = $true)][string]$Repo,
  [string]$Bundle = (Join-Path (Split-Path $PSScriptRoot) 'HomeWatch-history.bundle')
)
$ErrorActionPreference = 'Stop'
$git = (Get-Command git -ErrorAction SilentlyContinue).Source
if (-not $git) { throw 'git is not installed. Install it (winget install Git.Git), open a new window and run this again.' }
if (-not (Test-Path $Bundle)) { throw "No history bundle at $Bundle. Run pull-pack.ps1 first." }
$Bundle = (Resolve-Path $Bundle).Path
$Repo = [IO.Path]::GetFullPath($Repo)

function G {
  $out = & $git -C $Repo @args
  if ($LASTEXITCODE) { throw "git $($args -join ' ') failed (exit $LASTEXITCODE)." }
  $out
}

# The branch the main PC had checked out when it made the pack.
$heads = @(& $git bundle list-heads $Bundle)
if ($LASTEXITCODE -or -not $heads) { throw "The bundle can't be read: $Bundle" }
$headSha = (@($heads | Where-Object { $_ -match ' HEAD$' }) | Select-Object -First 1) -replace ' .*$', ''
$branch = $null
foreach ($h in $heads) {
  if ($h -match '^([0-9a-f]+) refs/heads/(.+)$' -and $Matches[1] -eq $headSha -and $Matches[2] -ne 'public') { $branch = $Matches[2]; break }
}
if (-not $branch) { throw 'The pack doesn''t say which branch the main PC is on.' }

if (-not (Test-Path (Join-Path $Repo '.git'))) {
  New-Item -ItemType Directory -Force $Repo | Out-Null
  G init -q | Out-Null
  G remote add pack $Bundle | Out-Null
  G fetch -q pack | Out-Null
  G symbolic-ref HEAD "refs/heads/$branch" | Out-Null
  G reset -q "pack/$branch" | Out-Null   # HEAD and index only: the files stay as they are
  G branch -q "--set-upstream-to=pack/$branch" | Out-Null
  $diff = @(G status --porcelain --untracked-files=no)
  Write-Output "Made $Repo a git repository on $branch."
  if ($diff.Count) {
    Write-Output "$($diff.Count) file(s) here differ from the pack's commit (edits made on this PC, or an older unpack). See: git -C `"$Repo`" status"
    Write-Output "To take the pack's versions and drop those differences: git -C `"$Repo`" checkout -- ."
  }
} else {
  G remote set-url pack $Bundle | Out-Null   # each pack lands in a new place
  G fetch -q pack | Out-Null
  $cur = (G symbolic-ref --short HEAD).Trim()
  if ($cur -ne $branch) { Write-Output "Note: the main PC is on $branch, this folder on $cur. Updating $cur." }
  $old = (G rev-parse HEAD).Trim()
  & $git -C $Repo merge -q --ff-only "pack/$cur"
  if ($LASTEXITCODE) {
    throw "Couldn't move forward: this PC has its own commits on $cur, or edited files the update changes. Nothing was changed. See git -C `"$Repo`" status, and send your changes back as a patch (SETUP.md)."
  }
  $new = (G rev-parse HEAD).Trim()
  if ($new -eq $old) { Write-Output 'Already up to date.' }
  else {
    Write-Output "Updated: $(@(G log --oneline "$old..$new").Count) new commit(s)."
    & $git -C $Repo diff --quiet $old $new -- companion
    if ($LASTEXITCODE -eq 1) { Write-Output 'The companion changed: run companion\install-companion.ps1 again (it restarts it).' }
  }
}
Write-Output "This PC: $((G log -1 '--format=%h %cs %s').Trim())"
Write-Output 'Same commit number as "git log -1 --oneline" on the main PC = same version.'
