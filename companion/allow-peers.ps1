<#
.SYNOPSIS
  Lets this PC's HomeWatch companion receive what it listens for: Claude
  sessions from your other PCs (UDP 47811), and the announcements devices on
  your home network multicast anyway (mDNS 5353, SSDP 1900), for the
  new-device watch. Run it once on each PC; Windows asks for admin rights.

.DESCRIPTION
  Adds two Windows Firewall rules:
   - "HomeWatch: Claude sessions from your other PCs": inbound UDP 47811, only
     from private address ranges (local subnet, 10.x, 172.16-31.x, 192.168.x,
     100.64-127.x). The companion itself decides what to accept: only packets
     from a home network (Windows calls it Private, or you confirmed it on the
     board) or from the WireGuard peers in %USERPROFILE%\.homewatch\peers.txt.
   - "HomeWatch: device announcements (new-device watch)": inbound UDP 5353 and
     1900 to Windows PowerShell, from the local subnet, on Private networks
     only. The companion only listens on a network you confirmed as yours, and
     never answers.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File companion\allow-peers.ps1           # add the rules
  powershell -ExecutionPolicy Bypass -File companion\allow-peers.ps1 -Remove   # take them away again
#>
param([switch]$Remove)

$name = 'HomeWatch: Claude sessions from your other PCs'   # keep in step with $PeerRuleName in homewatch-companion.ps1
$watchName = 'HomeWatch: device announcements (new-device watch)'
$ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  # Ask Windows to run this again as admin (you'll see its "allow changes?" prompt).
  $args2 = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"")
  if ($Remove) { $args2 += '-Remove' }
  try { Start-Process powershell.exe -Verb RunAs -ArgumentList $args2 -Wait }
  catch { Write-Host "Not changed: admin rights were declined." -ForegroundColor Yellow; exit 1 }
  if ($Remove) { Write-Host 'The rules are gone (if they were there).' }
  else {
    foreach ($n in $name, $watchName) {
      if (Get-NetFirewallRule -DisplayName $n -ErrorAction SilentlyContinue) { Write-Host "Done: '$n' is in place." -ForegroundColor Green }
      else { Write-Host "'$n' wasn't added." -ForegroundColor Yellow }
    }
  }
  # A "Block" for PowerShell on Public networks (Windows adds one when its
  # "allow this app?" prompt is cancelled or Public is left unticked) beats any
  # allow rule there. Harmless at home, but Windows calls a WireGuard tunnel
  # Public, so sharing over WireGuard would be blocked: say how to fix that.
  $blocks = @(Get-NetFirewallApplicationFilter -Program $ps -ErrorAction SilentlyContinue | Get-NetFirewallRule |
      Where-Object { $_.Direction -eq 'Inbound' -and $_.Action -eq 'Block' -and $_.Enabled -eq 'True' -and "$($_.Profile)" -match 'Public|Any' })
  if (-not $Remove -and $blocks.Count) {
    Write-Host ''
    Write-Host 'Note: Windows blocks PowerShell from receiving on Public networks (from its earlier prompt).' -ForegroundColor Yellow
    Write-Host 'That is fine at home, but Windows treats a WireGuard tunnel as Public. Once WireGuard is set up,'
    Write-Host 'mark the tunnel Private (in an admin PowerShell, with your tunnel name):'
    Write-Host '  Set-NetConnectionProfile -InterfaceAlias "<tunnel name>" -NetworkCategory Private'
  }
  exit 0
}

Remove-NetFirewallRule -DisplayName $name -ErrorAction SilentlyContinue
Remove-NetFirewallRule -DisplayName $watchName -ErrorAction SilentlyContinue
if (-not $Remove) {
  New-NetFirewallRule -DisplayName $name -Description 'HomeWatch companion: Claude sessions shared by your other PCs (home network, WireGuard).' `
    -Direction Inbound -Protocol UDP -LocalPort 47811 -Action Allow -Profile Any `
    -RemoteAddress LocalSubnet, 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 100.64.0.0/10 | Out-Null
  New-NetFirewallRule -DisplayName $watchName -Description 'HomeWatch companion: hears the mDNS/SSDP announcements devices on your home network send anyway, to notice new devices. Receive only.' `
    -Direction Inbound -Protocol UDP -LocalPort 5353, 1900 -Program $ps -Action Allow -Profile Private -RemoteAddress LocalSubnet | Out-Null
}
